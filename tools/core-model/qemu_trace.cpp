// QEMU plugin that records traces for the core model (docs/CORE_MODEL.md,
// "Real programs"): every instruction that hart 0 completes, in user code, the
// kernel and the firmware, with the address of its load or store. For QEMU 10
// or newer, run by tools/core-model/record_qemu.sh:
//
//   -plugin libqemu_trace.so,out=DIR[,count=N[,memory=BYTES,disk=FILE],
//     window=NAME:PROGRAM:START...]
//
// A program says that it begins with the instruction `slti x0, x0, PROGRAM`,
// which does nothing (RISC-V leaves it free for such uses). PROGRAM 0 is what
// runs from the reset on. Every window becomes a trace DIR/NAME.trc.gz: the N
// instructions that follow the first START ones of its program. The windows
// must come in the order in which they are reached. After the last one QEMU
// ends. With memory=BYTES and disk=FILE there is also DIR/NAME.pages, with which
// the RTL can go on from there (restore.S): the registers, that much memory from
// kRam on, and what the window reads from the disk behind it, as records of a
// physical address and 4 KiB. DIR/instructions.txt says how many instructions
// each program had, a bit too many: a block of code that a trap interrupts
// counts as a whole.
#include <glib.h>
#include <unistd.h>

#include <cinttypes>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <tuple>
#include <unordered_map>
#include <vector>

extern "C" {
#include <qemu-plugin.h>
QEMU_PLUGIN_EXPORT int qemu_plugin_version = QEMU_PLUGIN_VERSION;
}

#include "trace.h"

namespace {

constexpr uint64_t kPageMask = 4095, kRam = 0x80000000, kDisk = 0xc80000000;
// For restore.S: where the registers go, in which order, and what lies before.
constexpr uint64_t kRestore = 0x8003c000, kState = 0x8003e000;
constexpr char kStateOrder[] =
    "time mtvec medeleg mideleg mie mip mscratch mcounteren menvcfg pc stvec sscratch sepc "
    "scause stval satp scounteren senvcfg fcsr pmpaddr0 pmpaddr1 pmpaddr2 pmpaddr3 pmpaddr4 "
    "pmpaddr5 pmpaddr6 pmpaddr7 pmpaddr8 pmpaddr9 pmpaddr10 pmpaddr11 pmpaddr12 pmpaddr13 "
    "pmpaddr14 pmpaddr15 pmpcfg0 pmpcfg2 ft0 ft1 ft2 ft3 ft4 ft5 ft6 ft7 fs0 fs1 fa0 fa1 fa2 "
    "fa3 fa4 fa5 fa6 fa7 fs2 fs3 fs4 fs5 fs6 fs7 fs8 fs9 fs10 fs11 ft8 ft9 ft10 ft11 "
    "mstatus";

// One instruction in a block of translated code. QEMU uses the same block at
// every virtual address its page is mapped to, so only its place in the block
// is fixed.
struct Code {
  Inst x;
  uint64_t offset;  // from the start of the block
  uint64_t pa;      // 0: not in memory
};

struct Window {
  std::string name;
  uint64_t program, start;
};

struct Recorder {
  std::string dir;
  std::deque<Window> windows;  // not recorded yet
  uint64_t count = 0;          // instructions of a window
  uint64_t memory = 0;         // bytes to save, 0: no .pages
  std::string disk;
  std::map<std::tuple<uint64_t, uint64_t, uint32_t>, Code> codes;

  std::vector<uint64_t> executed = {0};  // instructions of each program
  uint64_t program = 0;

  qemu_plugin_u64 recording;   // of each hart: 1 inside a window
  FILE* out = nullptr;
  uint64_t left = 0;           // instructions still to record
  uint64_t block_pc = 0;
  const Code* last = nullptr;  // the instruction started last, not written yet
  Record record;               // ... and its record
  bool trapped = false;
  uint64_t privilege = 0, asid = 0;
  std::unordered_map<uint64_t, uint64_t> pages;  // written page records

  qemu_plugin_register *x[32], *pc, *priv, *satp, *stvec, *mtvec, *sepc, *mepc;
  std::map<std::string, qemu_plugin_register*> by_name;
  uintptr_t ram = 0;  // where QEMU keeps the guest's address kRam
  FILE* saved = nullptr;  // NAME.pages
  FILE* disk_file = nullptr;
  std::set<uint64_t> disk_pages;  // in NAME.pages, as they were at first
};
// Never destroyed: QEMU calls End() after the destructors of this library.
Recorder& s = *new Recorder;

[[noreturn]] void Fail(const std::string& why) {
  std::fprintf(stderr, "qemu_trace: %s\n", why.c_str());
  std::_Exit(2);
}

uint64_t Get(qemu_plugin_register* reg) {
  static GByteArray* bytes = g_byte_array_new();
  g_byte_array_set_size(bytes, 0);
  uint64_t v = 0;
  if (qemu_plugin_read_register(reg, bytes) != sizeof v) Fail("cannot read a register");
  std::memcpy(&v, bytes->data, sizeof v);
  return v;
}

void Write(const Record& r) { std::fwrite(&r, sizeof r, 1, s.out); }

void SavePage(uint64_t pa, const void* bytes) {
  std::fwrite(&pa, sizeof pa, 1, s.saved);
  std::fwrite(bytes, kPageMask + 1, 1, s.saved);
}

// The registers and all memory that is not zero.
void SaveState(const std::string& path) {
  s.saved = std::fopen(path.c_str(), "wb");
  if (!s.disk_file) s.disk_file = std::fopen(s.disk.c_str(), "rb");
  if (!s.saved || !s.disk_file) Fail("cannot write " + path + " or read " + s.disk);
  static const char zero[kPageMask + 1] = {};
  for (uint64_t at = 0; at < s.memory; at += sizeof zero) {
    const void* page = reinterpret_cast<const void*>(s.ram + at);
    if (!std::memcmp(page, zero, sizeof zero)) continue;
    if (kRam + at >= kRestore && kRam + at <= kState) Fail("the memory for restore.S is in use");
    SavePage(kRam + at, page);
  }
  uint64_t state[(kPageMask + 1) / 8] = {};
  size_t n = 0;
  std::istringstream order(kStateOrder);
  for (std::string name; order >> name; n++) {
    if (!s.by_name[name]) Fail("QEMU has no register " + name);
    state[n] = Get(s.by_name[name]);
    if (name == "mstatus") state[n] = (state[n] & ~UINT64_C(0x1800)) | s.privilege << 11;
  }
  for (int i = 1; i < 32; i++) state[n++] = Get(s.x[i]);
  SavePage(kState, state);
}

// Says where a page is, the first time and whenever that changes.
void Page(uint64_t va, uint64_t pa) {
  va &= ~kPageMask;
  pa &= ~kPageMask;
  const uint64_t tagged = int64_t(va) < 0 ? va : va | s.asid << 40;
  uint64_t& known = s.pages.try_emplace(tagged, va).first->second;
  if (known == pa) return;
  known = pa;
  Write({tagged, pa, 0, kPageRecord});
  if (!s.saved || pa < kDisk || !s.disk_pages.insert(pa).second) return;
  char page[kPageMask + 1];
  if (pread(fileno(s.disk_file), page, sizeof page, off_t(pa - kDisk)) != sizeof page)
    Fail("cannot read " + s.disk);
  SavePage(pa, page);
}

void Open(const Window& w) {
  const std::string path = s.dir + "/" + w.name + ".trc.gz";
  s.out = popen(("gzip -1 > '" + path + "'").c_str(), "w");
  if (!s.out) Fail("cannot write " + path);
  std::fprintf(s.out, "%s\n", kTraceHeader);
  s.left = s.count;
  s.last = nullptr;
  s.trapped = false;
  s.pages.clear();
  s.disk_pages.clear();
  s.privilege = Get(s.priv);
  // The model learns the address space from writes to satp.
  const uint64_t satp = Get(s.satp);
  s.asid = satp >> 44 & 0xffff;
  if (satp) Write({s.block_pc - 4, satp, 0x18029073, 1u << 24});  // csrw satp, t0
  if (s.memory) SaveState(s.dir + "/" + w.name + ".pages");
}

void Close() {
  if (pclose(s.out) != 0) Fail("gzip failed");
  s.out = nullptr;
  if (s.saved && std::fclose(s.saved) != 0) Fail("cannot write the memory");
  s.saved = nullptr;
}

// The instruction before the one at `pc` has ended: writes it, unless it is
// the one that a trap was taken for. That one runs again, or never.
void Finish(uint64_t pc) {
  if (!s.last) return;
  if (pc != s.record.pc + s.last->x.len) {
    s.privilege = Get(s.priv);
    if (pc == (Get(s.privilege == 3 ? s.mtvec : s.stvec) & ~UINT64_C(3))) {
      s.trapped = true;
      if (Get(s.privilege == 3 ? s.mepc : s.sepc) == s.record.pc) return;
    }
  }
  Write(s.record);
  s.left--;
}

// ---- what QEMU calls ----

void Execute(unsigned hart, void* data) {
  const Code& c = *static_cast<const Code*>(data);
  const uint64_t pc = s.block_pc + c.offset;
  Finish(pc);
  if (s.left == 0) {
    Close();
    qemu_plugin_u64_set(s.recording, hart, 0);
    if (s.windows.empty()) std::exit(0);
    return;
  }
  s.last = &c;
  s.record = {pc, 0, c.x.insn, uint32_t(s.privilege) << 24 | (s.trapped ? kTrapRecord : 0)};
  s.trapped = false;
  if (c.pa) Page(pc, c.pa);
  const auto reg = [](int n) { return Get(s.x[n & 31]); };
  const uint32_t bits = c.x.insn;
  if (c.x.cls == kAmo || c.x.cls == kCsr) s.record.aux = reg(c.x.rs1);
  if (c.x.cls == kDiv) s.record.aux = DivCycles(bits, reg(c.x.rs1), reg(c.x.rs2));
  if (WritesSatp(c.x)) s.asid = s.record.aux >> 44 & 0xffff;
  if (IsSfence(bits))
    s.record.aux = (reg(bits >> 15) >> 12 & 0x7ffffff) | (reg(bits >> 20) & 0xffff) << 32;
}

void Access(unsigned hart, qemu_plugin_meminfo_t info, uint64_t va, void*) {
  if (!s.out || hart != 0) return;
  if (s.last->x.cls == kLoad || s.last->x.cls == kStore) s.record.aux = va;
  if (const qemu_plugin_hwaddr* h = qemu_plugin_get_hwaddr(info, va))
    Page(va, qemu_plugin_hwaddr_phys_addr(h));
}

void Block(unsigned hart, void* instructions) {
  if (hart != 0) return;
  uint64_t& executed = s.executed[s.program];
  // The RTL can only go on outside the firmware, which uses mstatus.MPP.
  const bool start = !s.out && !s.windows.empty() && s.windows.front().program == s.program &&
                     s.windows.front().start <= executed && (!s.memory || Get(s.priv) != 3);
  if (s.out || start) s.block_pc = Get(s.pc);
  if (start) {
    Open(s.windows.front());
    s.windows.pop_front();
    qemu_plugin_u64_set(s.recording, hart, 1);
  }
  executed += uintptr_t(instructions);
}

void Begin(unsigned hart, void* program) {
  if (hart != 0) return;
  s.program = uintptr_t(program);
  if (s.executed.size() <= s.program) s.executed.resize(s.program + 1);
}

void Translate(qemu_plugin_id_t, qemu_plugin_tb* tb) {
  const size_t n = qemu_plugin_tb_n_insns(tb);
  const uint64_t first = qemu_plugin_tb_vaddr(tb);
  qemu_plugin_register_vcpu_tb_exec_cb(tb, Block, QEMU_PLUGIN_CB_R_REGS,
                                       reinterpret_cast<void*>(n));
  for (size_t i = 0; i < n; i++) {
    qemu_plugin_insn* insn = qemu_plugin_tb_get_insn(tb, i);
    uint32_t bits = 0;
    qemu_plugin_insn_data(insn, &bits, sizeof bits);
    const uint64_t va = qemu_plugin_insn_vaddr(insn);
    const uintptr_t host = reinterpret_cast<uintptr_t>(qemu_plugin_insn_haddr(insn));
    // The firmware starts here, without address translation.
    if (!s.ram && va == kRam) s.ram = host;
    const uint64_t pa = s.ram && host ? host - s.ram + kRam : 0;
    if ((bits & 0xfffff) == 0x2013)  // slti x0, x0, PROGRAM
      qemu_plugin_register_vcpu_insn_exec_cb(insn, Begin, QEMU_PLUGIN_CB_NO_REGS,
                                             reinterpret_cast<void*>(uintptr_t(bits >> 20)));
    if (s.count == 0) continue;
    Code& c = s.codes[{pa, va - first, bits}];
    c = {Decode(0, bits), va - first, pa};
    qemu_plugin_register_vcpu_insn_exec_cond_cb(insn, Execute, QEMU_PLUGIN_CB_R_REGS,
                                                QEMU_PLUGIN_COND_NE, s.recording, 0, &c);
    qemu_plugin_register_vcpu_mem_cb(insn, Access, QEMU_PLUGIN_CB_NO_REGS, QEMU_PLUGIN_MEM_RW,
                                     nullptr);
  }
}

void Start(qemu_plugin_id_t, unsigned hart) {
  if (hart != 0) return;
  GArray* list = qemu_plugin_get_registers();
  for (unsigned i = 0; i < list->len; i++) {
    const auto& r = g_array_index(list, qemu_plugin_reg_descriptor, i);
    if (i < 32) s.x[i] = r.handle;  // the first ones are x0 to x31
    s.by_name[r.name] = r.handle;
  }
  g_array_free(list, true);
  const std::pair<const char*, qemu_plugin_register**> wanted[] = {
      {"pc", &s.pc},       {"priv", &s.priv}, {"satp", &s.satp}, {"stvec", &s.stvec},
      {"mtvec", &s.mtvec}, {"sepc", &s.sepc}, {"mepc", &s.mepc}};
  for (const auto& w : wanted)
    if (!(*w.second = s.by_name[w.first])) Fail(std::string("QEMU has no register ") + w.first);
}

void End(qemu_plugin_id_t, void*) {
  if (s.out) Close();
  for (const Window& w : s.windows)
    std::fprintf(stderr, "qemu_trace: %s was never reached\n", w.name.c_str());
  FILE* f = std::fopen((s.dir + "/instructions.txt").c_str(), "w");
  if (!f) Fail("cannot write in " + s.dir);
  for (size_t i = 0; i < s.executed.size(); i++)
    std::fprintf(f, "%zu %" PRIu64 "\n", i, s.executed[i]);
  std::fclose(f);
}

}  // namespace

extern "C" QEMU_PLUGIN_EXPORT int qemu_plugin_install(qemu_plugin_id_t id, const qemu_info_t*,
                                                      int argc, char** argv) {
  for (int i = 0; i < argc; i++) {
    const std::string arg = argv[i], key = arg.substr(0, arg.find('='));
    const std::string value = arg.substr(arg.find('=') + 1);
    if (key == "out") {
      s.dir = value;
    } else if (key == "count") {
      s.count = std::strtoull(value.c_str(), nullptr, 10);
    } else if (key == "memory") {
      s.memory = std::strtoull(value.c_str(), nullptr, 10);
    } else if (key == "disk") {
      s.disk = value;
    } else if (key == "window") {
      const size_t a = value.find(':'), b = value.rfind(':');
      if (a == b) Fail("bad " + arg);
      s.windows.push_back({value.substr(0, a), std::strtoull(&value[a + 1], nullptr, 10),
                           std::strtoull(&value[b + 1], nullptr, 10)});
    } else {
      Fail("no option " + key);
    }
  }
  if (s.dir.empty() || s.windows.empty() != (s.count == 0)) Fail("needs out, count and window");
  s.recording = {qemu_plugin_scoreboard_new(sizeof(uint64_t)), 0};
  qemu_plugin_register_vcpu_init_cb(id, Start);
  qemu_plugin_register_vcpu_tb_trans_cb(id, Translate);
  qemu_plugin_register_atexit_cb(id, End, nullptr);
  return 0;
}

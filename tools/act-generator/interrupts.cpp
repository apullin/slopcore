// The tests of interrupts: InterruptsS and InterruptsSm.
// Derived from riscv-arch-test: copyright, licences and changes in generator.h.
#include <algorithm>

#include "privileged.h"

using std::string;

namespace {

struct Interrupt {
  const char* name;
  int bit;                         // in mip
  const char* macro;               // RVTEST_SET_{macro}_INT_M raises it
  const char* guard = nullptr;     // defined if it exists, or UDB_{name}_INTR_IMPL
  const char* trigger = "cp_trigger";  // coverpoint
};
const std::vector<Interrupt> kInterrupts = {
    {"MEI", 11, "MEXT"},
    {"MTI", 7, "MTIME"},
    {"MSI", 3, "MSW"},
    {"LCOFI", 13, "LCOFI", "SSCOFPMF_SUPPORTED"},
    {"SEI", 9, "SEXT"},
    {"STI", 5, "STIME"},
    {"SSI", 1, "SSW"},
    // by a write to mip or sip
    {"MIP_SEIP", 9, "MIP_SEIP", "UDB_SEI_INTR_IMPL", "cp_trigger_reg_mip_seip"},
    {"MIP_SSIP", 1, "MIP_SSIP", "UDB_SSI_INTR_IMPL", "cp_trigger_reg_mip_ssip"},
    {"SIP_SSIP", 1, "SIP_SSIP", "UDB_SSI_INTR_IMPL", "cp_trigger_reg_sip_ssip"},
    {"SIP_LCOFIP", 13, "SIP_LCOFIP", "SSCOFPMF_SUPPORTED"},
    // with menvcfg.STCE = 0 or 1
    {"SSTC_STCE0", 5, "SSTC_STCE0", "SSTC_SUPPORTED", "cp_trigger_sti_sstc"},
    {"SSTC_STCE1", 5, "SSTC_STCE1", "SSTC_SUPPORTED", "cp_trigger_sti_sstc"},
};
const size_t kMachine = 0, kSupervisor = 3, kByWrite = 7;  // first ones in the table

const Interrupt& Find(const string& name) {
  for (const Interrupt& i : kInterrupts)
    if (name == i.name) return i;
  Fail("no interrupt " + name);
}
string Guard(const Interrupt& i) { return i.guard ? i.guard : F("UDB_{}_INTR_IMPL", i.name); }

// The tests that boot in M or S mode, for interrupts in one of the modes.
Script Start(Test& t, const string& boot, const string& mode) {
  Script s{t, {{"boot", boot}, {"priv", mode}, {"lower", Str(boot != mode)}}};
  const bool m = boot == "M";
  s["cg"] = m ? "InterruptsSm_cg" : "InterruptsS_cg";
  s["ip"] = m ? "mip" : "sip";
  s["ie"] = m ? "mie" : "sie";
  s["status"] = m ? "mstatus" : "sstatus";
  s["field"] = m ? "MIE" : "SIE";
  s["status_mask"] = m ? "0x88" : "0x22";
  // the timer for wfi
  s["timer"] = m ? "MTIME" : "SSTC";
  s["timer_guard"] = m ? "UDB_MTI_INTR_IMPL" : "SSTC_SUPPORTED";
  s["timer_mask"] = m ? "0x80" : "0x20";
  s["timer_ie"] = m ? "MTIE" : "STIE";
  s["timer_ip"] = m ? "MTIP" : "STIP";
  s["boot_text"] = m ? "" : " via T-SBI";
  s(R"(
@def no_delegation
@if boot M
#ifdef S_SUPPORTED
csrw mideleg, zero # mideleg = zeros
#endif // S_SUPPORTED
@end
@end
@def enter
@if lower 1
RVTEST_TSBI_GOTO_{priv}MODE # enter {priv}-mode
@end
@end
@def leave
@if lower 1
RVTEST_TSBI_GOTO_{boot}MODE # return to {boot}-mode
@end
@end
@def enable_stce
@regs stce
# Enable menvcfg.STCE{boot_text}
#if __riscv_xlen == 64
LI(x{stce}, MENVCFG_STCE)
@direct csrs menvcfg, x{stce}
#else
LI(x{stce}, MENVCFGH_STCE)
@direct csrs menvcfgh, x{stce}
#endif
@free stce
@end
)");
  return s;
}

void Use(Script& s, const Interrupt& i) {
  s["type"] = i.name;
  s["macro"] = i.macro;
  s["guard"] = Guard(i);
}

// A coverpoint has another name if the interrupt is raised by a T-SBI call.
string Label(Script& s, const string& coverpoint, const string& type = "", bool delegated = false) {
  const bool machine = s["boot"] == "M", lower = s["lower"] == "1", user = s["priv"] == "U";
  auto is = [&type](std::initializer_list<const char*> types) {
    return std::find(types.begin(), types.end(), type) != types.end();
  };
  bool tsbi = false;
  if (Starts(coverpoint, "cp_priority")) tsbi = lower;
  else if (coverpoint == "cp_trigger_sti_sstc") tsbi = user && is({"SSTC_STCE1"});
  else if (coverpoint == "cp_enable_one")
    tsbi = machine ? lower && is({"MSI", "MTI", "STI", "LCOFI"}) : is({"STI", "LCOFI"});
  else if (coverpoint == "cp_trigger")
    tsbi = (machine && lower && is({"MSI", "MTI"})) || (user && is({"STI", "LCOFI", "SIP_LCOFIP"})) ||
           (machine && lower && !delegated && is({"LCOFI", "SIP_LCOFIP"}));
  return coverpoint + (tsbi ? "_tsbi" : "");
}

void TriggerS(Script& s) {
  s(R"(
@chunk trigger_{priv}
@header cp_trigger / cp_trigger_reg / cp_trigger_sti_sstc: Trigger each interrupt in {priv} mode with sie=1s x stvec.MODE=DIRECT/VECTORED x sstatus.SIE=0/1
@regs tmp
)");
  for (size_t n = kSupervisor; n < kInterrupts.size(); n++) {
    const Interrupt& i = kInterrupts[n];
    // The handler in S-mode could not write stimecmp for U-mode.
    if (s["priv"] == "U" && i.name == string("SSTC_STCE0")) continue;
    Use(s, i);
    s["cp"] = Label(s, i.trigger, i.name);
    s(R"(
@for mode 0 1
@for enable 0 1
#ifdef {guard}
#ifdef UDB_STVEC_MODES_{mode}
LI(x{tmp}, -1)
csrw sie, x{tmp} # sie = 1s
LI(x{tmp}, 1)
{mode:csrc|csrs} stvec, x{tmp} # stvec.mode = {mode}
LI(x{tmp}, 0x22) # SIE, SPIE
{enable:csrc|csrs} sstatus, x{tmp} # sstatus.SIE = {enable}
auipc x{tmp}, 0 # nonzero valid address
csrw stval, x{tmp} # stval = nonzero
@case priv_{priv}_{type}_mode_{mode}_enable_{enable}
@enter
RVTEST_SET_{macro}_INT_{priv} # Set the interrupt
RVTEST_IDLE_FOR_INTERRUPT(x{tmp}) # Wait for interrupt to fire
RVTEST_CLR_{macro}_INT_{priv} # Clear the interrupt if the handler hasn't done so
@leave
#endif // UDB_STVEC_MODES_{mode}
#endif // {guard}

@end
@end
)");
  }
  s("@free tmp");
}

void TriggerSm(Script& s) {
  s(R"(
@chunk trigger_{priv}
@header cp_trigger / cp_trigger_reg / cp_trigger_sti_sstc: Trigger each interrupt in {priv} mode with mie=1s x mideleg = zeros/ones x mtvec.MODE=DIRECT/VECTORED x mstatus.SIE=0/1 x mstatus.MIE=0/1
@regs tmp
)");
  for (size_t n = kMachine; n < kInterrupts.size(); n++)
    for (int ones : {0, 1}) {
      Use(s, kInterrupts[n]);
      s["ones"] = Str(ones);
      s["cp"] = Label(s, kInterrupts[n].trigger, kInterrupts[n].name, ones);
      s(R"(
@for mode 0 1
@for sie 0 1
@for mie 0 1
#ifdef {guard}
@if ones 1
#ifdef S_SUPPORTED // only test delegation if S_SUPPORTED
@end
#ifdef UDB_MTVEC_MODES_{mode}
@if ones 0
#ifdef S_SUPPORTED // only write mideleg if S_SUPPORTED
@end
LI(x{tmp}, {ones:0|-1})
csrw mideleg, x{tmp} # mideleg = {ones:zeros|ones}
@if ones 0
#endif // S_SUPPORTED
@end
LI(x{tmp}, 1)
{mode:csrc|csrs} mtvec, x{tmp} # mtvec.mode = {mode}
LI(x{tmp}, -1)
csrw mie, x{tmp} # mie = 1s
LI(x{tmp}, 0x88) # MIE, MPIE
{mie:csrc|csrs} mstatus, x{tmp} # mstatus.MIE = {mie}
LI(x{tmp}, 0x22) # SIE, SPIE
{sie:csrc|csrs} mstatus, x{tmp} # mstatus.SIE = {sie}
auipc x{tmp}, 0 # nonzero valid address
csrw mtval, x{tmp} # mtval = nonzero
#ifdef S_SUPPORTED
csrw stval, x{tmp} # stval = nonzero
#endif // S_SUPPORTED
#ifdef H_SUPPORTED
csrw mtval2, x{tmp} # mtval2 = nonzero
csrw htval, x{tmp} # htval = nonzero
LI(x{tmp}, 0x2083) # transformed lw x1, 0(x0)
csrw mtinst, x{tmp} # mtinst = nonzero
csrw htinst, x{tmp} # htinst = nonzero
#endif // H_SUPPORTED
@case priv_{priv}_{type}_mideleg_{ones:zeros|ones}_mode_{mode}_sie_{sie}_mie_{mie}
@enter
RVTEST_SET_{macro}_INT_{priv} # Set the interrupt
RVTEST_IDLE_FOR_INTERRUPT(x{tmp}) # Wait for interrupt to fire
RVTEST_CLR_{macro}_INT_{priv} # Clear the interrupt if the handler hasn't done so
@leave
#endif // UDB_MTVEC_MODES_{mode}
@if ones 1
#endif // S_SUPPORTED
@end
#endif // {guard}

@end
@end
@end
)");
    }
  s("@free tmp");
}

void Enable(Script& s) {
  s(R"(
@chunk enable_{priv}
@header cp_enable_one / cp_enable_zero: Enable each interrupt in {priv} mode with {status}.{field} = 1, {ie} = only/others
@regs tmp
)");
  for (size_t n = s["boot"] == "M" ? kMachine : kSupervisor; n < kByWrite; n++)
    for (bool only : {true, false}) {
      const Interrupt& i = kInterrupts[n];
      Use(s, i);
      s["value"] = Str(only ? 1 << i.bit : ~(1 << i.bit));
      s["enable"] = only ? "only" : "others";
      s["cp"] = only ? Label(s, "cp_enable_one", i.name) : "cp_enable_zero";
      s(R"(
#ifdef {guard}
@no_delegation
LI(x{tmp}, {status_mask})
csrs {status}, x{tmp} # {status}.{field} = 1
LI(x{tmp}, {value})
csrw {ie}, x{tmp} # {ie} = {type} {enable}
@case priv_{priv}_{type}_{ie}_{enable}
@enter
RVTEST_SET_{macro}_INT_{priv} # Set the interrupt
RVTEST_IDLE_FOR_INTERRUPT(x{tmp}) # Wait for interrupt to fire
RVTEST_CLR_{macro}_INT_{priv} # Clear the interrupt if the interrupt handler hasn't done so
@leave
#endif // {guard}

)");
    }
  s("@free tmp");
}

// Two interrupts at the same time, which differ in one CSR.
void Priority(Script& s, const string& csr) {
  const bool by_ie = csr == "mie" || csr == "sie", by_mideleg = csr == "mideleg";
  // MEI and SEI often have the same source, so SEI is a write to mip then.
  const std::vector<string> types = s["boot"] == "M"
      ? std::vector<string>{"MEI", "MTI", "MSI", "MIP_SEIP", "STI", "SSI", "LCOFI"}
      : std::vector<string>{"SEI", "STI", "SSI", "LCOFI"};
  s["csr"] = csr;
  s["mode"] = s["priv"];
  s["status_bits"] = by_mideleg ? "0xaa" : s["status_mask"];
  s(R"(
@chunk priority_{csr}_{priv}
@header cp_priority_{csr}: Priority of pairs of interrupts distinguished by {csr} in {priv} mode that are otherwise enabled and pending
@regs tmp check
)");
  s["cp"] = Label(s, "cp_priority_" + csr);

  auto raise = [&](const char* op, const std::vector<string>& raised, const std::vector<string>& pair) {
    s["op"] = op;
    for (const string& type : raised) {
      Use(s, Find(type));
      s["known"] = Str(type == pair[0] || type == pair[1]);
      s(R"(
@if known 0
#ifdef {guard}
@end
RVTEST_{op}_{macro}_INT_{priv} # {op} {type}
@if known 0
#endif // {guard}
@end
)");
    }
  };
  for (size_t a = 0; a < types.size(); a++)
    for (size_t b = a + 1; b < types.size(); b++) {
      const std::vector<string> pair = {types[a], types[b]}, &raised = by_ie ? types : pair;
      const int both = 1 << Find(types[a]).bit | 1 << Find(types[b]).bit;
      int raised_mask = 0;
      for (const string& type : raised) raised_mask |= 1 << Find(type).bit;
      s["first"] = types[a];
      s["second"] = types[b];
      s["guard1"] = Guard(Find(types[a]));
      s["guard2"] = Guard(Find(types[b]));
      s["raised_mask"] = Hex(raised_mask, 4);
      s["enabled"] = Str(by_ie ? both : -1);
      s["enabled_hex"] = by_ie ? Hex(both, 4) : "-0x1";
      for (const string& delegated : by_mideleg ? pair : std::vector<string>{""}) {
        // Only the interrupts of S-mode can be delegated.
        const int bit = by_mideleg ? Find(delegated).bit : 0;
        if (by_mideleg && bit % 4 != 1) continue;
        s["delegated"] = delegated;
        s["deleg_mask"] = Hex(1 << bit, 4);
        s["bin"] = F("priv_{}_{}_{}", s["priv"], types[a], types[b]) + (by_mideleg ? "_deleg_" + delegated : "");
        s(R"(
#ifdef {guard1}
#ifdef {guard2}
@if csr mideleg
#ifdef S_SUPPORTED
LI(x{tmp}, {deleg_mask})
csrw mideleg, x{tmp} # mideleg = {delegated}
#endif // S_SUPPORTED
@else
@no_delegation
@end
LI(x{tmp}, {status_bits})
csrs {status}, x{tmp} # {status}.{field} = 1
LI(x{tmp}, 0)
csrw {ie}, x{tmp} # {ie} = 0
@enter
)");
        raise("SET", raised, pair);
        s(R"(
RVTEST_IDLE_FOR_INTERRUPT(x{tmp}) # Wait until every raised interrupt is pending
@case {bin}
@direct csrr x{check}, {ip}
LI(x{tmp}, {raised_mask})
and x{check}, x{check}, x{tmp} # raised interrupts that are pending
@check check
LI(x{tmp}, {enabled})
@direct csrw {ie}, x{tmp} # {ie} = {enabled_hex}
)");
        raise("CLR", raised, pair);
        s(R"(
@leave
#endif // {guard2}
#endif // {guard1}

)");
      }
    }
  s("@free tmp check");
}

const char kWfi[] = R"(
@let mode {boot}
@chunk wfi_{priv}
@header cp_wfi: WFI until the timer interrupt in {priv} mode with {status}.{field} = 0/1
@if priv U
#ifndef S_SUPPORTED // U-mode WFI only waits when S-mode is not implemented
@end
@regs count tmp
@let tws 0
@if priv M
@let tws 0 1
@let cp cp_wfi_m
@end
@for tw {tws}
@for enable 0 1
#ifdef {timer_guard}
@no_delegation
@if boot S
@enable_stce
@end
LI(x{tmp}, 0x200000)
@direct {tw:csrc|csrs} mstatus, x{tmp} # mstatus.TW = {tw}
LI(x{tmp}, {status_mask})
{enable:csrc|csrs} {status}, x{tmp} # {status}.{field} = {enable}
LI(x{tmp}, {timer_mask})
csrw {ie}, x{tmp} # {ie}.{timer_ie} = 1
@case priv_{priv}_tw_{tw}_{field}_{enable}
@enter
RVTEST_SET_{timer}_INT_SOON_{priv} # timer interrupt after RVMODEL_TIMER_INT_SOON_DELAY
LA(x{count}, rvtest_trap_count)
LREG x{count}, 0(x{count}) # trap count before waiting
1:
LA(x{tmp}, rvtest_trap_count)
LREG x{tmp}, 0(x{tmp})
bne x{tmp}, x{count}, 2f # timer interrupt taken
@let masked {lower}{enable}
@if masked 00
csrr x{tmp}, {ip}
andi x{tmp}, x{tmp}, {timer_mask} # {ip}.{timer_ip}
bnez x{tmp}, 2f # timer interrupt pending but masked
@end
wfi
j 1b
2:
RVTEST_CLR_{timer}_INT_{priv} # Clear the timer interrupt
@leave
#endif // {timer_guard}

@end
@end
@free count tmp
@if priv U
#endif // S_SUPPORTED
@end
)";

const char kWfiTimeout[] = R"(
@let mode {boot}
@chunk wfi_timeout_{priv}
@header cp_wfi_timeout: WFI timeout in {priv} mode with {status}.{field} = 0/1 x {ie}.{timer_ie} = 0/1
@regs tmp
@let tws 1
@if priv U
@let tws 1 0
@end
@for tw {tws}
@for enable 0 1
@for timer 0 1
@if tw 0
#ifdef S_SUPPORTED // U-mode WFI also times out with TW = 0 when S-mode exists
@let cp cp_wfi_timeout_tw_zero
@end
LI(x{tmp}, 0x200000)
@direct {tw:csrc|csrs} mstatus, x{tmp} # mstatus.TW = {tw}
LI(x{tmp}, {status_mask})
{enable:csrc|csrs} {status}, x{tmp} # {status}.{field} = {enable}
@if timer 0
LI(x{tmp}, 0x0)
@else
LI(x{tmp}, {timer_mask})
@end
csrw {ie}, x{tmp} # {ie}.{timer_ie} = {timer}
@case priv_{priv}_tw_{tw}_{field}_{enable}_{timer_ie}_{timer}
@enter
wfi # nothing is pending, so this times out and traps as an illegal instruction
@leave
@if tw 0
#endif // S_SUPPORTED
@end

@end
@end
@end
@free tmp
)";

const char kWriteStip[] = R"(
@let mode M
@chunk write_stip_sstc
@header cp_write_stip_sstc: With menvcfg.STCE = 1, write stimecmp = 0s/1s x mip.STIP = 0/1 and read STIP back
@regs tmp
#ifdef SSTC_SUPPORTED
csrw mideleg, zero # mideleg = zeros
csrw mie, zero # mie = 0 so a pending STIP is not taken
@enable_stce
@for ones 0 1
@for stip 0 1
RVTEST_{ones:SET|CLR}_SSTC_INT_{priv} # stimecmp = {ones:zeros|ones}
@case priv_{priv}_stimecmp_{ones:zeros|ones}_STIP_{stip} | cp_write_stip_sstc_{stip:csrrc|csrrs}
RVTEST_{stip:CLR|SET}_STIME_INT_{priv} # Write mip.STIP = {stip}
csrr x{tmp}, mip # mip.STIP = 1 only when stimecmp = 0s
andi x{tmp}, x{tmp}, 0x20 # STIP
@check tmp

@end
@end
#endif // SSTC_SUPPORTED

@free tmp
)";

}  // namespace

void InterruptsS(Test& t, const string& mode) {
  Script s = Start(t, "S", mode);
  TriggerS(s);
  Enable(s);
  Priority(s, "sip");
  Priority(s, "sie");
  if (mode == "S") s(kWfi);
  s(kWfiTimeout);
}

void InterruptsSm(Test& t, const string& mode) {
  Script s = Start(t, "M", mode);
  TriggerSm(s);
  Enable(s);
  Priority(s, "mip");
  Priority(s, "mie");
  s(kWfi);
  if (mode != "M") s(kWfiTimeout);
  Priority(s, "mideleg");
  if (mode == "M") s(kWriteStip);
}

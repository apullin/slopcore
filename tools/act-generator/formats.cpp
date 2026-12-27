// How the instructions of a vector test are written: load the operands, run
// the instruction, check the result. One function per kind of instruction,
// the tables of the suites say which types it writes.
// Derived from riscv-arch-test: copyright, licences and changes in generator.h.
#include "generator.h"

using std::string;

namespace {

// The operand that is not a vector register, or vs1, as assembly.
string Second(const Test& t, const Params& p) {
  unsigned needs = t.format->needs;
  if (needs & kVs1) return F("v{}", p[kVs1]);
  if (needs & kRs1) return F("x{}", p[kRs1]);
  if (needs & kFs1) return F("f{}", p[kFs1]);
  if (needs & kImm) return Str(*p.imm);
  return "";
}

// "vadd.vv v1, v2, v3, v0.t"
string TestLine(const Test& t, const Params& p) {
  unsigned needs = t.format->needs;
  Lines operands = {needs & kRd ? F("x{}", p[kRd]) : needs & kFd ? F("f{}", p[kFd]) : F("v{}", p[kVd])};
  if (needs & kVs2) operands.push_back(F("v{}", p[kVs2]));
  string second = Second(t, p);
  if (!second.empty()) operands.insert(operands.begin() + (Has(t, kSourceFirst) ? 1 : operands.size()), second);
  if (!p.mask.empty()) operands.push_back(needs & kMask ? "v0" : "v0.t");
  return t.instr + " " + Join(operands, ", ");
}

void LoadScalar(Test& t, const Params& p, Lines& setup) {
  if (t.format->needs & kRs1) setup.push_back(F("LI (x{}, {})", p[kRs1], *p.rs1));
  if (t.format->needs & kFs1) setup.push_back(LoadFloat(t, "fs1", p[kFs1], *p.fs1, t.sew));
}

void Return(Test& t, int vl_reg) {
  if (vl_reg >= 0) t.x.Return(1u << vl_reg);
}

}  // namespace

// The result is a vector: vd = vs2 op (vs1, rs1, fs1 or an immediate), or
// without one or both of these.
Code Arithmetic(Test& t, Params& p) {
  const Format& f = *t.format;
  const bool masked = !p.mask.empty(), scalar = f.scalars & kVd;
  const bool one_source = !(f.needs & (kVs1 | kRs1 | kFs1 | kImm));
  const Num lmul = Has(t, kMoveWhole) ? BaseLmul(t) : p.lmul;
  Code c;
  for (Operand op : {kVs1, kVs2, kVd})
    if (f.needs & op) UseValues(t, p.values(op));

  if (Has(t, kSaturates)) c.setup.push_back("csrwi vxsat, 0");
  Code body;
  if (masked) body.setup = SetMask(t, p);
  if (!p.vxrm.empty()) {
    const char* bits = p.vxrm == "rnu" ? "0x0" : p.vxrm == "rne" ? "0x2" : p.vxrm == "rdn" ? "0x4" : "0x6";
    Add(body.setup, {F("# Clear vxrm and vcsr, then set vxrm = {}", p.vxrm), "csrci vcsr, 0x6",
                     F("csrsi vcsr, {}", bits)});
  }

  // vd gets values up to VLMAX to see that the tail stays, and so does vs2 if
  // the instruction may read its tail.
  const Num vd_lmul = scalar ? Num(1) : f.wide & kVd ? lmul * 2 : lmul;
  const int vd_sew = f.wide & kVd ? 2 * t.sew : t.sew;
  // With one source the original loads a wide vd as twice as many elements.
  std::vector<Load> loads = {{kVd, p.length ? int(kVlmax) : scalar ? 1 : p.vl,
                              one_source ? t.sew : vd_sew, Max(vd_lmul, 1)}};
  if (f.needs & kVs2) {
    // Not SizeOf: the original takes vs2 for the index of vrgatherei16.vv when
    // it chooses registers and values, but not here.
    const double size = t.info.extends ? t.info.extends : f.wide & kVs2 ? 2 : 1;
    const Num vs2_lmul = f.masks & kVs2 ? Num(1) : lmul * Num(size);
    loads.push_back({kVs2, p.length && Has(t, kKeepsAll) ? int(kVlmax) : p.vl, int(t.sew * size),
                     one_source ? Max(vs2_lmul, 1) : vs2_lmul});
  }
  if (f.needs & kVs1 && !(p[kVs1] == p[kVs2] && p.length && Has(t, kKeepsAll)))
    loads.push_back({kVs1, p.vl, t.sew, lmul});
  int vl_reg;
  Add(body.setup, LoadVectors(t, p, loads, &vl_reg));
  LoadScalar(t, p, body.setup);
  body.setup.push_back(SetVtype(p, t.sew, vl_reg));
  Return(t, vl_reg);
  c.test = {TestLine(t, p)};

  // The check of a group of 8 needs the registers of the sources.
  if (f.needs & kVs2 && !one_source) {
    t.v.Release(kVs2);
    t.v.Release(kVs1);
  }
  CheckOptions options;
  options.compress = Has(t, kCompress);
  options.scalar = scalar;
  body.check = CheckVector(t, p, vd_lmul, vd_sew, options);
  if (masked) t.v.Return(1);
  OnlyIfSupported(body, lmul);

  if (Has(t, kSaturates)) {
    t.chunk.signature++;
    c.check = {"# Run SIGUPD to see if vxsat was correctly set",
               F("RVTEST_SIGUPD_VXSAT(x{}, x{}, x{}, {}, {}_str)", t.x.sig, t.x.link, t.x.temp, t.label, t.label)};
  }
  Add(c.setup, body.setup);
  Add(c.check, body.check);
  if (Has(t, kFloat)) SetRounding(t, p, c);
  return c;
}

// The result is a mask.
Code MaskResult(Test& t, Params& p) {
  const Format& f = *t.format;
  const bool masked = !p.mask.empty(), overwrites_mask = masked && p[kVd] == 0;
  Code c;
  int copy = 0;  // register with a copy of the mask
  if (masked) c.setup = SetMask(t, p, overwrites_mask);
  if (overwrites_mask && p.length) {
    copy = t.v.TakeGroup(1);
    Add(c.setup, {"# Because vd = v0, we will not overwrite it with a mask value, instead because the",
                  F("# operation will overwrite v0, we will store a copy of the mask in v{}", copy),
                  F("vmand.mm v{}, v0, v0", copy)});
  }

  std::vector<Load> loads;
  for (Operand op : {kVd, kVs2, kVs1}) {
    if (!(f.needs & op) || (op == kVd && copy)) continue;
    UseValues(t, p.values(op));
    if (f.masks & op) loads.push_back({op, kVlmax, t.sew, 1});
    else loads.push_back({op, p.vl, t.sew, Has(t, kFloat) ? p.lmul : Max(p.lmul, 1)});
  }
  LoadScalar(t, p, c.setup);
  int vl_reg;
  Lines load = LoadVectors(t, p, loads, &vl_reg);
  Add(c.setup, load);
  c.setup.push_back(SetVtype(p, t.sew, vl_reg));
  c.test = {TestLine(t, p)};

  CheckOptions options;
  options.mask_result = true;
  options.mask_reg = copy;
  c.check = CheckVector(t, p, 1, t.sew, options);
  if (p.length) {
    Add(c.check, {
        "# After a length suite sigupd, we need to do the operation as if vl=vlmax as that is a valid behavior",
        "# in the tail, according to the spec. None of the registers involved in the operation could have been",
        "# clobbered in the sigupd, however, in the case of a masked instruction with vd = v0, v0 was overwritten.",
        "# So, we may have to recover that value.",
    });
    if (copy) c.check.push_back(F("vmand.mm v0, v{}, v{}", copy, copy));
    if (p[kVd] == p[kVs1] || p[kVd] == p[kVs2]) Add(c.check, load);
    if (f.masks & kVs2)
      Add(c.check, {"# The spec says for mask-logical and vmsbf, vmsif, and vmsof, that the vlmax check is run at LMUL=8, SEW=8",
                    F("vsetvli x{}, x0, e8, m8, tu, mu", p.temp)});
    else
      c.check.push_back(SetVtype(p, t.sew, vl_reg, true));
    c.check.push_back(c.test[0]);
    c.check.push_back("# This sigupd variant saves this result to the signature in non-selfcheck mode, and no-ops in selfcheck mode");
    Add(c.check, CheckMaskAtVlmax(t, p));
    if (copy) t.v.ReturnGroup(copy);
  }
  if (masked && !overwrites_mask) t.v.Return(1);
  Return(t, vl_reg);
  OnlyIfSupported(c, p.lmul);
  if (Has(t, kFloat)) SetRounding(t, p, c);
  return c;
}

// vd[0] = vs1[0] op all of vs2
Code Reduction(Test& t, Params& p) {
  const bool masked = !p.mask.empty(), overwrites_mask = masked && p[kVd] == 0;
  const int sew = t.sew * int(SizeOf(t, kVd));
  Code c;
  UseValues(t, p.values(kVs1));
  UseValues(t, p.values(kVs2));
  int copy = 0;  // register with a copy of the mask
  if (masked) c.setup = SetMask(t, p, overwrites_mask);
  if (overwrites_mask && p.length) {
    copy = t.v.TakeGroup(1);
    Add(c.setup, {"# vd = v0, and the operation will be masked, so we cannot load a value for vd here. Instead, because this is",
                  "# a length suite test we will make a copy of the mask, so that when the operation later overwrites it, it can",
                  "# still be retrieved", F("vmand.mm v{}, v0, v0", copy)});
  }
  std::vector<Load> loads;
  if (!copy) {
    loads.push_back({kVd, p.length ? int(kVlmax) : 1, sew, 1});
    UseValues(t, p.values(kVd));
  }
  loads.push_back({kVs2, p.vl, t.sew, p.lmul});
  loads.push_back({kVs1, 1, sew, 1});
  int vl_reg;
  Add(c.setup, LoadVectors(t, p, loads, &vl_reg));
  c.setup.push_back(SetVtype(p, t.sew, vl_reg));
  Return(t, vl_reg);
  c.test = {TestLine(t, p)};
  CheckOptions options;
  options.scalar = true;
  options.mask_reg = copy;
  c.check = CheckVector(t, p, 1, sew, options);
  if (copy) t.v.ReturnGroup(copy);
  else if (masked) t.v.Return(1);
  OnlyIfSupported(c, p.lmul);
  if (Has(t, kFloat)) SetRounding(t, p, c);
  return c;
}

// The result is an x or f register.
Code ToScalar(Test& t, Params& p) {
  const bool masked = !p.mask.empty(), first_only = t.format->scalars & kVs2;
  Code c;
  UseValues(t, p.values(kVs2));
  if (masked) c.setup = SetMask(t, p);
  int vl_reg;
  Add(c.setup, LoadVectors(t, p, {{kVs2, first_only ? 1 : p.vl, t.sew, first_only ? Num(1) : p.lmul}}, &vl_reg));
  c.setup.push_back(SetVtype(p, t.sew, vl_reg));
  Return(t, vl_reg);
  c.test = {TestLine(t, p)};
  c.check = {t.format->needs & kRd ? CheckInt(t, p[kRd]) : CheckFloat(t, p[kFd])};
  if (masked) t.v.Return(1);
  OnlyIfSupported(c, p.lmul);
  return c;
}

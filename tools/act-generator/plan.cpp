// Reads testplans/NAME.csv: one instruction per line, one column per
// coverpoint. "x" asks for the coverpoint, any other word is the end of its
// name: "nv0" under cp_vd is cp_vd_nv0.
// Derived from riscv-arch-test: copyright, licences and changes in generator.h.
#include <fstream>

#include "generator.h"

using std::string;

namespace {

// cp_custom columns that stand for several coverpoints (without cp_custom_).
// Those with none are for the coverage model only.
const std::map<string, const char*> kParts = {
    {"wvv", "vdOverlapTopVs2_vd_vs2_lmul1 vdOverlapTopVs1_vd_vs1_lmul1 "
            "vdOverlapTopVs2_vd_vs2_lmul2 vdOverlapTopVs1_vd_vs1_lmul2 "
            "vdOverlapTopVs2_vd_vs2_lmul4 vdOverlapTopVs1_vd_vs1_lmul4"},
    {"wvv_all", "allVdOverlapTopVs2_vd_vs2_lmul1 allVdOverlapTopVs2_vd_vs2_lmul2 "
                "allVdOverlapTopVs2_vd_vs2_lmul4 allVdOverlapTopVs1_vd_vs1_lmul1 "
                "allVdOverlapTopVs1_vd_vs1_lmul2 allVdOverlapTopVs1_vd_vs1_lmul4"},
    {"wwv", "vdOverlapTopVs1_vd_vs1_lmul1 vdOverlapTopVs1_vd_vs1_lmul2 "
            "vdOverlapTopVs1_vd_vs1_lmul4"},
    {"wwv_all", "allVdOverlapTopVs1_vd_vs1_lmul1 allVdOverlapTopVs1_vd_vs1_lmul2 "
                "allVdOverlapTopVs1_vd_vs1_lmul4"},
    {"wvx", "allVdOverlapTopVs2_vd_vs2_lmul1 allVdOverlapTopVs2_vd_vs2_lmul2 "
            "allVdOverlapTopVs2_vd_vs2_lmul4"},
    {"wvx_all", "allVdOverlapTopVs2_vd_vs2_lmul1 allVdOverlapTopVs2_vd_vs2_lmul2 "
                "allVdOverlapTopVs2_vd_vs2_lmul4"},
    {"shift_vv", "vshift_upperbits_vs1_ones"},
    {"shift_vx", "vshift_upperbits_rs1_ones"},
    {"shift_wv", "vdOverlapBtmVs2_vd_vs2_lmul1 vdOverlapBtmVs2_vd_vs2_lmul2 "
                 "vdOverlapBtmVs2_vd_vs2_lmul4 vshiftn_upperbits_vs1_ones"},
    {"shift_wx", "vdOverlapBtmVs2_vd_vs2_lmul1 vdOverlapBtmVs2_vd_vs2_lmul2 "
                 "vdOverlapBtmVs2_vd_vs2_lmul4 vshiftn_upperbits_rs1_ones"},
    {"shift_wi", "allVdOverlapBtmVs2_vd_vs2_lmul1 allVdOverlapBtmVs2_vd_vs2_lmul2 "
                 "allVdOverlapBtmVs2_vd_vs2_lmul4"},
    {"shift_wi_all", ""},
    {"vindexVV", "vindexedges_index_ge_vlmax vindexedges_index_gt_vl_lt_vlmax"},
    {"vindexVX", ""},
    {"maskwrite_masked", "vmask_write_lmulge1 vmask_write_v0_masked"},
    {"maskwrite_unmasked", "vmask_write_lmulge1"},
    {"red", "element0Masked vmask_write_v0_masked voffgroup_vd_lmul2 voffgroup_vd_lmul4 "
            "voffgroup_vd_lmul8 voffgroup_vs1_lmul2 voffgroup_vs1_lmul4 voffgroup_vs1_lmul8"},
    {"wred", "element0Masked vmask_write_v0_masked vreductionw_vd_vs1_emul_16 voffgroup_vd_lmul2 "
             "voffgroup_vd_lmul4 voffgroup_vs1_lmul2 voffgroup_vs1_lmul4"},
    {"vreductionw", ""},
    {"vext2", "vext2_overlapping_vd_vs2"},
    {"vext4", "vext4_overlapping_vd_vs2"},
    {"vext8", "vext8_overlapping_vd_vs2"},
    {"gprwrite", "gprWriting_vstart_eq_vl"},
    {"vmv_s_x", "voffgroup_vd_lmul2 voffgroup_vd_lmul4 voffgroup_vd_lmul8"},
    {"vmv_x_s", "gprWriting_vstart_eq_vl voffgroup_vs2_lmul2 voffgroup_vs2_lmul4 "
                "voffgroup_vs2_lmul8"},
};
const string kCustom = "cp_custom_";

}  // namespace

std::vector<Instruction> ReadPlan(const string& path) {
  std::ifstream file(path);
  if (!file) Fail("cannot read " + path);
  std::vector<Instruction> plan;
  Lines columns;
  for (string line; std::getline(file, line);) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    Lines cells = Split(line, ',');
    if (columns.empty()) {
      columns = cells;
      continue;
    }
    if (cells.size() != columns.size()) Fail(path + ": a line with another number of fields: " + line);
    Instruction instr;
    bool rv64 = false;
    for (size_t i = 0; i < cells.size(); i++) {
      const string &column = columns[i], &cell = cells[i];
      if (column == "Instruction") instr.name = cell;
      else if (column == "Type") instr.type = cell;
      else if (cell.empty()) continue;
      else if (column == "RV32" || column == "RV64" || Starts(column, "EFFEW")) {
        if (cell != "x") Fail(path + ": " + column + " is neither x nor empty: " + line);
        if (column == "RV64") rv64 = true;
        if (column[0] == 'E') instr.sews += std::stoi(column.substr(5));
      }
      else if (!Starts(column, "c") && column != "std_vec") Fail(path + ": unknown column " + column);
      else {
        string name = cell == "x" ? column : column + "_" + cell;
        auto parts = kParts.find(Starts(name, kCustom) ? name.substr(kCustom.size()) : "");
        if (parts == kParts.end()) instr.coverpoints.push_back(name);
        else if (*parts->second)
          for (const string& part : Split(parts->second, ' ')) instr.coverpoints.push_back(kCustom + part);
      }
    }
    if (rv64) plan.push_back(instr);
  }
  return plan;
}

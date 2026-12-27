// The testbench of the memory queue and the load pipe once more, with the real
// store queue (tb/sv/slop_ooo_pair.sv) instead of the one that ooo_mem_tb.cpp
// plays. What it finds for a load, reports, and gives to the cache is compared
// with the model.
#define STORE_QUEUE
#include "ooo_mem_tb.cpp"

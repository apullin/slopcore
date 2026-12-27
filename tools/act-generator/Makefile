# Writes the official tests that riscv-arch-test has only as a Python
# generator (generator.h). scripts/generate_act_tests.sh runs it.
#
#   make                  the program
#   make check            its random numbers against Python's
#   make compare SOURCE=<riscv-arch-test> REFERENCE=<tests of the original>
#                         writes the tests of SUITES, shows what is different
BUILD    ?= ../../build/act-generator
CXX      ?= c++
CXXFLAGS ?= -O2
CXXFLAGS += -std=c++17 -Wall -Wextra -Werror -pthread
SOURCE   ?= ../../third_party/riscv-arch-test
JOBS     ?= 4
# All that have a checksum.
SUITES   ?= $(shell awk '!/^\#/ { printf "%s%s", sep, $$1; sep = "," }' checksums.txt)

OBJS := $(patsubst %.cpp,$(BUILD)/%.o,$(filter-out random_test.cpp,$(wildcard *.cpp)))

$(BUILD)/act-generator: $(OBJS)
	$(CXX) $(CXXFLAGS) $^ -o $@

$(BUILD)/%.o: %.cpp generator.h privileged.h
	@mkdir -p $(BUILD)
	$(CXX) $(CXXFLAGS) -c $< -o $@

.PHONY: check compare
check: $(BUILD)/random_test
	$<
$(BUILD)/random_test: $(addprefix $(BUILD)/,random_test.o random.o registers.o text.o)
	$(CXX) $(CXXFLAGS) $^ -o $@

compare: $(BUILD)/act-generator
	$< $(SOURCE) $(BUILD)/tests $(SUITES) $(JOBS)
	./compare.sh $(BUILD)/tests $(REFERENCE) $(SUITES)

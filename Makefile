# ssd-fw-validation-lab build
#
#   make              build shared library + unit test binary
#   make test         run C unit tests and the pytest system suite
#   make unit         run C unit tests only
#   make sanitize     unit tests with AddressSanitizer + UBSan
#   make campaign     run the validation campaign and build the dashboard
#   make clean

CC      ?= gcc
CFLAGS  ?= -O2 -g
override CFLAGS += -std=c11 -Wall -Wextra -Werror -Wshadow -Wconversion -Wno-sign-conversion \
           -fPIC -Ifirmware/include
PYTHON  ?= python3
BUILD   ?= build

SRC      := $(wildcard firmware/src/*.c)
OBJ      := $(patsubst firmware/src/%.c,$(BUILD)/obj/%.o,$(SRC))
UNIT_SRC := $(wildcard tests/unit/*.c)

.PHONY: all lib unit sanitize test system campaign clean

all: lib $(BUILD)/unit_tests

lib: $(BUILD)/libssdsim.so

$(BUILD)/obj/%.o: firmware/src/%.c $(wildcard firmware/include/*.h)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/libssdsim.so: $(OBJ)
	$(CC) -shared -o $@ $^

$(BUILD)/unit_tests: $(SRC) $(UNIT_SRC) $(wildcard tests/unit/*.h) $(wildcard firmware/include/*.h)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -Itests/unit $(SRC) $(UNIT_SRC) -o $@

unit: $(BUILD)/unit_tests
	./$(BUILD)/unit_tests

sanitize:
	$(MAKE) BUILD=build-san CFLAGS="-O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all" unit

system: lib
	$(PYTHON) -m pytest

test: unit system

campaign: lib
	$(PYTHON) tools/run_campaign.py --out results
	$(PYTHON) tools/dashboard.py --results results --out results/dashboard.html

clean:
	rm -rf build build-san results

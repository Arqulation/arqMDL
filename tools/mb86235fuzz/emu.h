/* Copyright (c) 2026 Magnominus
 * SPDX-License-Identifier: GPL-2.0-or-later */

// For tools/mb86235fuzz.cpp: the little of MAME's emu.h that its MB86235 (mb86235.h, mb86235ops.cpp and
// the interpreter's functions of mb86235.cpp) uses, so that those compile as they are without MAME's
// tree. BIT does what MAME's does; the device and memory classes are stand-ins the fuzzer fills in: the
// buses mask their addresses to their width, as MAME's spaces do, and call the fuzzer. MAME's fatalerror
// throws mb86235fuzz_throw, which ends the test (the fuzzer skips it).
//
// Like MAME's, nothing here includes <math.h>: <cmath> leaves only the C library's double log and fabs
// in the global namespace, which is what mb86235ops.cpp's unqualified log(f) and fabs(f) call in MAME.

#ifndef MB86235FUZZ_EMU_H
#define MB86235FUZZ_EMU_H

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <memory>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

using offs_t = uint32_t;
using s8 = int8_t;
using u8 = uint8_t;
using s16 = int16_t;
using u16 = uint16_t;
using s32 = int32_t;
using u32 = uint32_t;
using s64 = int64_t;
using u64 = uint64_t;

#define ATTR_COLD
#define DECLARE_DEVICE_TYPE(Type, Class)

enum endianness_t { ENDIANNESS_LITTLE, ENDIANNESS_BIG };
enum { AS_PROGRAM = 0, AS_DATA = 1, AS_IO = 2, AS_OPCODES = 3 };

// What MAME's fatalerror carries here: the format string only.
struct mb86235fuzz_throw {
	const char* what;
};

template <typename... Args>
[[noreturn]] inline void fatalerror(const char* format, Args&&...) {
	throw mb86235fuzz_throw{format};
}

namespace util {
template <typename T, typename U>
constexpr T make_bitmask(U n) {
	return T((unsigned(n) < (8 * sizeof(T)) ? (std::make_unsigned_t<T>(1) << n) : std::make_unsigned_t<T>(0)) - 1);
}

class disasm_interface {
public:
	virtual ~disasm_interface() = default;
};
}  // namespace util

template <typename T, typename U>
constexpr T BIT(T x, U n) noexcept {
	return (x >> n) & T(1);
}

class machine_config {};
class device_t {};
class address_map {};
class device_state_entry {};

class address_space_config {
public:
	address_space_config() {}
};

// MAME's memory_access<...>::cache and ::specific: the address masked to the space's width, then the
// fuzzer's bus (0 program, 1 data A, 2 data B, 3 external).
uint64_t mb86235fuzz_read(int bus, offs_t a);
void mb86235fuzz_write(int bus, offs_t a, uint64_t d);

template <int AddrWidth>
struct mb86235fuzz_bus {
	int bus = 0;
	static constexpr offs_t mask = offs_t((uint64_t(1) << AddrWidth) - 1);
	uint64_t read_qword(offs_t a) { return mb86235fuzz_read(bus, a & mask); }
	uint32_t read_dword(offs_t a) { return uint32_t(mb86235fuzz_read(bus, a & mask)); }
	void write_dword(offs_t a, uint32_t d) { mb86235fuzz_write(bus, a & mask, d); }
};

template <int AddrWidth, int DataWidth, int AddrShift, endianness_t Endian>
struct memory_access {
	using cache = mb86235fuzz_bus<AddrWidth>;
	using specific = mb86235fuzz_bus<AddrWidth>;
};

// MAME's optional_device: the fuzzer points it at its device.
template <typename T>
class optional_device {
public:
	T* operator->() const { return ptr; }
	explicit operator bool() const { return ptr != nullptr; }
	template <typename U>
	void set_tag(U&& tag) {
		(void) tag;
	}
	T* ptr = nullptr;
};

void mb86235fuzz_instruction_hook(offs_t pc);

class cpu_device {
public:
	using space_config_vector = std::vector<std::pair<int, const address_space_config*>>;
	cpu_device() {}
	virtual ~cpu_device() {}
	void set_icountptr(int& icount) { (void) icount; }
	void debugger_instruction_hook(offs_t pc) { mb86235fuzz_instruction_hook(pc); }

protected:
	virtual void device_start() {}
	virtual void device_reset() {}
	virtual uint32_t execute_min_cycles() const noexcept { return 1; }
	virtual uint32_t execute_max_cycles() const noexcept { return 1; }
	virtual void execute_run() = 0;
	virtual space_config_vector memory_space_config() const = 0;
	virtual void state_string_export(const device_state_entry& entry, std::string& str) const {
		(void) entry;
		(void) str;
	}
	virtual std::unique_ptr<util::disasm_interface> create_disassembler() = 0;
};

#endif

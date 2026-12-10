/* Copyright (c) 2026 Magnominus
 * SPDX-License-Identifier: GPL-2.0-or-later */

// For tools/sharcfuzz.cpp: the little of MAME's emu.h that its SHARC (sharc.h, sharcinternal.ipp,
// sharcops.hxx, compute.hxx, sharcdma.hxx, sharcops_table.cpp and the interpreter's functions of
// sharc.cpp) uses, so that those compile as they are without MAME's tree. Helpers that compute
// something (BIT, util::sext, util::make_bitmask, the rotates and multiplies) do what MAME's do on an
// x86-64 build, a shift by the type's width included (x86 takes the count modulo the width); the
// device, memory and timer classes are stand-ins the fuzzer fills in. MAME's fatalerror and
// emu_fatalerror throw sharcfuzz_throw, which ends the test (the fuzzer skips it).

#ifndef SHARCFUZZ_EMU_H
#define SHARCFUZZ_EMU_H

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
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
#define ACCESSING_BITS_0_15 ((mem_mask & 0x000000000000ffffU) != 0)
#define TIMER_CALLBACK_MEMBER(name) void name(s32 param)
#define DECLARE_DEVICE_TYPE(Type, Class)
#define LOG(...) ((void) 0)

enum endianness_t { ENDIANNESS_LITTLE, ENDIANNESS_BIG };
enum { AS_PROGRAM = 0, AS_DATA = 1 };
enum { CLEAR_LINE = 0, ASSERT_LINE = 1 };

// What MAME's fatalerror and emu_fatalerror carry here: the format string only (the arguments are
// MAME's string_format ones, some of them std::string).
struct sharcfuzz_throw {
	const char* what;
};

template <typename... Args>
[[noreturn]] inline void fatalerror(const char* format, Args&&...) {
	throw sharcfuzz_throw{format};
}

class emu_fatalerror {
public:
	template <typename... Args>
	emu_fatalerror(const char* format, Args&&...) : what(format) {}
	const char* what;
};

// Shifts by the type's width or more are done with the count modulo the width, as x86-64 does.
namespace sharcfuzz_detail {
template <typename T>
constexpr T shl(T x, unsigned n) {
	return T(x << (n & (8 * sizeof(T) - 1)));
}
template <typename T>
constexpr T shr(T x, unsigned n) {
	return T(x >> (n & (8 * sizeof(T) - 1)));
}
}  // namespace sharcfuzz_detail

namespace util {
template <typename T, typename U>
constexpr T make_bitmask(U n) {
	return T((unsigned(n) < (8 * sizeof(T)) ? (std::make_unsigned_t<T>(1) << n) : std::make_unsigned_t<T>(0)) - 1);
}

template <typename T, typename U>
constexpr std::make_signed_t<T> sext(T value, U width) noexcept {
	using S = std::make_signed_t<T>;
	unsigned const s = unsigned(8 * sizeof(T) - width);
	return sharcfuzz_detail::shr(S(sharcfuzz_detail::shl(std::make_unsigned_t<T>(value), s)), s);
}

template <typename T, typename U>
inline T* little_endian_cast(U* p) {
	return reinterpret_cast<T*>(p);
}

class disasm_interface {
public:
	virtual ~disasm_interface() = default;
};
}  // namespace util

template <typename T, typename U>
constexpr T make_bitmask(U n) {
	return util::make_bitmask<T>(n);
}

template <typename T, typename U>
constexpr T BIT(T x, U n) noexcept {
	return sharcfuzz_detail::shr(x, unsigned(n)) & T(1);
}

template <typename T, typename U, typename V>
constexpr T BIT(T x, U n, V w) {
	return sharcfuzz_detail::shr(x, unsigned(n)) & util::make_bitmask<T>(w);
}

constexpr uint32_t rotl_32(uint32_t val, int shift) noexcept {
	shift &= 31;
	return shift ? (val << shift) | (val >> (32 - shift)) : val;
}

constexpr uint32_t rotr_32(uint32_t val, int shift) noexcept {
	shift &= 31;
	return shift ? (val >> shift) | (val << (32 - shift)) : val;
}

constexpr int64_t mul_32x32(int32_t a, int32_t b) noexcept {
	return int64_t(a) * int64_t(b);
}

constexpr uint64_t mulu_32x32(uint32_t a, uint32_t b) noexcept {
	return uint64_t(a) * uint64_t(b);
}

constexpr int32_t mul_32x32_shift(int32_t a, int32_t b, uint8_t shift) noexcept {
	return int32_t((int64_t(a) * int64_t(b)) >> shift);
}

constexpr uint32_t mulu_32x32_shift(uint32_t a, uint32_t b, uint8_t shift) noexcept {
	return uint32_t((uint64_t(a) * uint64_t(b)) >> shift);
}

// Time: only "never" or "some cycles from now" are told apart. The fuzzer drops a test that arms a
// timer (the delayed IOP write is the interpreter's only one).
struct attotime {
	int64_t cycles;
	static const attotime never;
};
inline const attotime attotime::never{-1};

void sharcfuzz_timer_armed();

class emu_timer {
public:
	void adjust(attotime t, s32 param = 0) {
		(void) param;
		if (t.cycles >= 0) {
			sharcfuzz_timer_armed();
		}
	}
};

class machine_config {};
class device_t {};
using device_type = const void*;
class address_map {};
class address_map_constructor {};
class device_state_entry {
public:
	int index() const { return 0; }
};

class address_space_config {
public:
	address_space_config() {}
};

// MAME's memory_view, as far as select and disable: the fuzzer's data bus looks at slot.
class memory_view {
public:
	memory_view() {}
	void select(int n) { slot = n; }
	void disable() { slot = -1; }
	int slot = -1;
};

// MAME's memory_access<...>::specific: the fuzzer points these at its own bus functions.
struct sharcfuzz_bus {
	void* ctx = nullptr;
	uint64_t (*rq)(void* ctx, offs_t a) = nullptr;
	void (*wq)(void* ctx, offs_t a, uint64_t d, uint64_t mask) = nullptr;
	uint32_t (*rd)(void* ctx, offs_t a) = nullptr;
	void (*wd)(void* ctx, offs_t a, uint32_t d) = nullptr;

	uint64_t read_qword(offs_t a) { return rq(ctx, a); }
	void write_qword(offs_t a, uint64_t d, uint64_t mask = ~uint64_t(0)) { wq(ctx, a, d, mask); }
	uint32_t read_dword(offs_t a) { return rd(ctx, a); }
	void write_dword(offs_t a, uint32_t d) { wd(ctx, a, d); }
};

template <int AddrWidth, int DataWidth, int AddrShift, endianness_t Endian>
struct memory_access {
	using specific = sharcfuzz_bus;
};

void sharcfuzz_flag_out(int n, int state);

struct devcb_write8 {
	template <unsigned Count>
	class array {
	public:
		struct line {
			unsigned n;
			void operator()(int state) const { sharcfuzz_flag_out(int(n), state); }
			int bind() { return 0; }
		};
		array() {
			for (unsigned i = 0; i < Count; i++) {
				lines[i].n = i;
			}
		}
		line& operator[](unsigned i) { return lines[i]; }

	private:
		line lines[Count];
	};
};

template <typename T, unsigned Count>
class required_shared_ptr_array {
public:
	T*& operator[](unsigned i) { return ptr[i]; }

private:
	T* ptr[Count] = {};
};

void sharcfuzz_instruction_hook(offs_t pc);

class cpu_device {
public:
	using space_config_vector = std::vector<std::pair<int, const address_space_config*>>;

	cpu_device() {}
	virtual ~cpu_device() {}

	struct running_machine {
		bool side_effects_disabled() const { return false; }
	};
	running_machine& machine() { return m_machine; }
	const char* tag() const { return ":sharc"; }
	bool started() const { return true; }
	bool allow_drc() const { return false; }

	void set_icountptr(int& icount) { m_icountptr = &icount; }
	// MAME's device_execute_interface::eat_cycles, while executing.
	void eat_cycles(int cycles) {
		if (cycles > *m_icountptr) {
			cycles = *m_icountptr;
		}
		*m_icountptr -= cycles;
	}
	void debugger_wait_hook() {}
	void debugger_instruction_hook(offs_t pc) { sharcfuzz_instruction_hook(pc); }
	attotime cycles_to_attotime(uint64_t cycles) const { return attotime{int64_t(cycles)}; }

protected:
	virtual void device_start() {}
	virtual void device_reset() {}
	virtual void device_pre_save() {}
	virtual void device_post_load() {}
	virtual uint32_t execute_min_cycles() const noexcept { return 1; }
	virtual uint32_t execute_max_cycles() const noexcept { return 1; }
	virtual void execute_run() = 0;
	virtual void execute_set_input(int inputnum, int state) {
		(void) inputnum;
		(void) state;
	}
	virtual space_config_vector memory_space_config() const = 0;
	virtual std::unique_ptr<util::disasm_interface> create_disassembler() = 0;
	virtual void state_import(const device_state_entry& entry) { (void) entry; }
	virtual void state_export(const device_state_entry& entry) { (void) entry; }

private:
	running_machine m_machine;
	int* m_icountptr = nullptr;
};

#endif

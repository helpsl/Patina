// C++ exceptions for WebAssembly, where the toolchain's own C++ library is built without them (wasi-sdk's): the few functions
// that `throw` and `catch` compile to with -fwasm-exceptions, over the engine's own unwinding (its exception-handling
// instructions, which every current browser has). What is thrown is caught by reading the function's own table of handlers
// (LSDA), and matched as the standard says: by its type or a public base. No exception specifications, no nested
// exceptions from destructors, one thread. Left out if the C++ library has its own (see CMakeLists.txt).

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <typeinfo>

namespace __cxxabiv1 {
// (libc++abi's own: enough of it to ask one whether it catches another)
class __shim_type_info : public std::type_info {
public:
    ~__shim_type_info() override;
    virtual void noop1() const;
    virtual void noop2() const;
    virtual bool can_catch(const __shim_type_info* thrown, void*& adjusted) const = 0;
};
} // namespace __cxxabiv1

namespace {

struct Exception {
    const __cxxabiv1::__shim_type_info* type;
    void* (*destroy)(void*);   // (a destructor returns `this` here)
    Exception* next;     // caught, under this one
    void* adjusted;      // what the handler gets
    int handlers;        // in how many it is now
    int64_t align;       // (what is thrown follows, aligned to 16)
};
static_assert(sizeof(Exception) % 16 == 0);

Exception* s_caught = nullptr;

Exception* Of(void* thrown) { return reinterpret_cast<Exception*>(thrown) - 1; }
void* Thrown(Exception* e) { return e + 1; }

uintptr_t Leb(const uint8_t*& p) {
    uintptr_t out = 0;
    for (unsigned shift = 0;; shift += 7) {
        const uint8_t b = *p++;
        out |= uintptr_t(b & 0x7f) << shift;
        if (!(b & 0x80))
            return out;
    }
}
intptr_t SignedLeb(const uint8_t*& p) {
    uintptr_t out = 0;
    unsigned shift = 0;
    uint8_t b;
    do {
        b = *p++;
        out |= uintptr_t(b & 0x7f) << shift;
        shift += 7;
    } while (b & 0x80);
    if ((b & 0x40) && shift < 8 * sizeof out)
        out |= ~uintptr_t(0) << shift;
    return static_cast<intptr_t>(out);
}

} // namespace

extern "C" {

// The compiler's: which landing pad an exception came to, its function's table, and (back) which handler takes it.
struct _Unwind_LandingPadContext {
    uintptr_t lpad_index;
    uintptr_t lsda;
    uintptr_t selector;
};
_Unwind_LandingPadContext __wasm_lpad_context;

void* __cxa_allocate_exception(size_t size) noexcept {
    auto* e = static_cast<Exception*>(std::malloc(sizeof(Exception) + size));
    if (!e)
        std::abort();
    std::memset(e, 0, sizeof *e);
    return Thrown(e);
}
void __cxa_free_exception(void* thrown) noexcept { std::free(Of(thrown)); }

[[noreturn]] void __cxa_throw(void* thrown, std::type_info* type, void* (*destroy)(void*)) {
    Exception* e = Of(thrown);
    e->type = static_cast<const __cxxabiv1::__shim_type_info*>(type);
    e->destroy = destroy;
    __builtin_wasm_throw(0, e);
}

// Called at a landing pad with what was thrown: sets the selector to the first handler there that takes it, 0 if none.
int _Unwind_CallPersonality(void* thrown) {
    auto* e = static_cast<Exception*>(thrown);
    __wasm_lpad_context.selector = 0;
    const auto* p = reinterpret_cast<const uint8_t*>(__wasm_lpad_context.lsda);
    if (!p)
        return 0;
    if (*p++ != 0xff)   // (landing pads' base: always the function's)
        std::abort();
    const uint8_t typeEncoding = *p++;
    const uint8_t* types = nullptr;
    if (typeEncoding != 0xff) {
        const uintptr_t offset = Leb(p);
        types = p + offset;
    }
    ++p;   // (the call sites' encoding: uleb128)
    const uintptr_t length = Leb(p);
    const uint8_t* actions = p + length;
    uintptr_t action = 0;
    for (uintptr_t i = 0; i <= __wasm_lpad_context.lpad_index; ++i) {
        Leb(p);   // (the landing pad: its index)
        action = Leb(p);
    }
    if (!action)
        return 0;   // a cleanup only
    for (const uint8_t* a = actions + action - 1;;) {
        const intptr_t filter = SignedLeb(a);
        const uint8_t* next = a;
        const intptr_t step = SignedLeb(a);
        if (filter > 0) {
            const auto* wanted = *(reinterpret_cast<const __cxxabiv1::__shim_type_info* const*>(types) - filter);
            void* adjusted = Thrown(e);
            if (!wanted || wanted->can_catch(e->type, adjusted)) {
                e->adjusted = adjusted;
                __wasm_lpad_context.selector = static_cast<uintptr_t>(filter);
                return 0;
            }
        }
        if (!step)
            return 0;
        a = next + step;
    }
}

void* __cxa_get_exception_ptr(void* thrown) noexcept { return static_cast<Exception*>(thrown)->adjusted; }

void* __cxa_begin_catch(void* thrown) noexcept {
    auto* e = static_cast<Exception*>(thrown);
    if (e->handlers < 0)
        e->handlers = -e->handlers;   // thrown again from a handler
    if (e != s_caught)
        e->next = s_caught, s_caught = e;
    ++e->handlers;
    return e->adjusted ? e->adjusted : Thrown(e);
}

void __cxa_end_catch() {
    Exception* e = s_caught;
    if (!e)
        return;
    if (e->handlers < 0) {   // on its way out again
        if (++e->handlers == 0)
            s_caught = e->next;
        return;
    }
    if (--e->handlers > 0)
        return;
    s_caught = e->next;
    if (e->destroy)
        e->destroy(Thrown(e));
    std::free(e);
}

[[noreturn]] void __cxa_rethrow() {
    Exception* e = s_caught;
    if (!e)
        std::abort();
    e->handlers = -e->handlers;
    e->adjusted = nullptr;
    __builtin_wasm_throw(0, e);
}

std::type_info* __cxa_current_exception_type() {
    return s_caught ? const_cast<__cxxabiv1::__shim_type_info*>(s_caught->type) : nullptr;
}

int __gxx_wasm_personality_v0() { std::abort(); }   // (named by the functions' tables; never called)

} // extern "C"

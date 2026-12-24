#pragma once
#include <cstdint>
#include <linux/audit.h>
#include <linux/filter.h>

namespace fd {

#if defined(__x86_64__)
constexpr uint32_t kAuditArch = AUDIT_ARCH_X86_64;
#elif defined(__aarch64__)
constexpr uint32_t kAuditArch = AUDIT_ARCH_AARCH64;
#elif defined(__arm__)
constexpr uint32_t kAuditArch = AUDIT_ARCH_ARM;
#elif defined(__mips__) && defined(__MIPSEL__) && defined(_ABIO32) && _MIPS_SIM == _ABIO32
constexpr uint32_t kAuditArch = AUDIT_ARCH_MIPSEL;
#else
#error "the call filters name no audit arch for this target"
#endif

inline sock_filter bpf_op(uint16_t code, uint32_t k, uint8_t jt = 0, uint8_t jf = 0)
{
    sock_filter f;
    f.code = code;
    f.jt = jt;
    f.jf = jf;
    f.k = k;
    return f;
}

}

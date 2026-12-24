#pragma once

namespace fd {

struct M500Lib {
    const char* name;
    bool system;
    const char* sha256;
};

constexpr M500Lib kM500Libs[] = {
    {"libc++.so", true, "7f13344b13d5207e3ee9916d3be74921a32b5472a6f84166b9316fe40035fc55"},
    {"libgsl.so", false, "2c22c250bf9befbef51d7cf2bad27b54ead96c553e8d4f4fab9e571df7e42420"},
    {"libadreno_utils.so", false, "db0ceeb9bba8b813018fd27b505928dd454be8345e2c98c38e531ba22c853a46"},
    {"libllvm-glnext.so", false, "eca21ceca0f3bc6b888d518f3809f6d64e393023293bd470331ca787e02b04b0"},
    {"libllvm-qgl.so", false, "ec4b7383174399a36903f87dd220cbb66980968a87fbe6dbb7fc46f89beb668f"},
    {"egl/libGLESv2_adreno.so", false, "ba4089ed6c17f4c29e087868d06408c4abc822fdf6c493cd68d2a1d44668e28d"},
    {"egl/libEGL_adreno.so", false, "c4886ee39893747a9dd1f8df32a20feba1fa337cafcfaefd25b5a9711ca0bcc0"},
};

struct M500Firmware {
    const char* name;
    const char* sha256;
};

constexpr M500Firmware kM500Firmware[] = {
    {"a610_zap.mdt", "a0798a1ae530390b730d954a3cbe9ec98325d2912845a6dd35536554186b24eb"},
    {"a610_zap.b00", "422ed7993d7cd924ba3200b1acd18c120b0a40f4357b55362eddcbe4a0c8e019"},
    {"a610_zap.b01", "21ce7a156d58156e2c8bf177666089f7384a387dd1b0c038524f38233328e6f6"},
    {"a610_zap.b02", "84c657996f3ec60a90d0c7223faad9b0700074fe00dc55596e0d3ba69b914d33"},
    {"a610_zap.elf", "f03ee6a4e09f6cdaeba2146c8c2ff52e4d80621749b380bfc5e74875f390e89e"},
    {"a630_sqe.fw", "413dbae60f122fe682a7c5500cb8788a6c0427b4c0b76abd6b08bb8061a10129"},
};
}

#include "lock.h"

#include "os.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

namespace fd::inst {

namespace {

std::string trim(std::string s)
{
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' '))
        s.pop_back();
    return s;
}

bool owner_ok(const std::string& s)
{
    if (s.empty())
        return false;
    for (char c : s)
        if (!(c >= 'a' && c <= 'z') && !(c >= 'A' && c <= 'Z') && !(c >= '0' && c <= '9') && c != ' ' && c != '-' &&
            c != '.' && c != '_')
            return false;
    return true;
}

std::string write_owner(const std::string& owner)
{
    return std::string("printf '%s\\n' '") + owner + "' > " + kUnitLock + "/owner";
}

}

InstanceLock::~InstanceLock() { release(); }

bool InstanceLock::take(const std::string& data, std::string& why)
{
#ifdef _WIN32
    (void)data;
    if (h_)
        return true;
    HANDLE h = CreateMutexW(nullptr, FALSE, L"Local\\funeos-install");
    if (!h) {
        why = "cannot make the installer's lock";
        return false;
    }
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(h);
        why = "The installer is already running.";
        return false;
    }
    h_ = h;
    return true;
#else
    if (fd_ >= 0)
        return true;
    std::string path = path_join(data, "run.lock");
    if (!make_dirs(data, true, Found::Strict)) {
        why = "cannot make " + data + " owner only";
        return false;
    }
    int fd = ::open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) {
        why = "cannot open " + path;
        return false;
    }
    if (flock(fd, LOCK_EX | LOCK_NB) != 0) {
        ::close(fd);
        why = "The installer is already running.";
        return false;
    }
    fd_ = fd;
    return true;
#endif
}

void InstanceLock::release()
{
#ifdef _WIN32
    if (h_)
        CloseHandle((HANDLE)h_);
    h_ = nullptr;
#else
    if (fd_ >= 0)
        ::close(fd_);
    fd_ = -1;
#endif
}

bool InstanceLock::held() const
{
#ifdef _WIN32
    return h_ != nullptr;
#else
    return fd_ >= 0;
#endif
}

std::string unit_lock_owner(const std::string& run, const std::string& boot)
{
    return std::string(kLockOwner) + " " + run + " " + boot;
}

std::string unit_lock_holder(Adb& adb)
{
    std::string out;
    int rc = -1;
    if (!adb.run(std::string("cat ") + kUnitLock + "/owner", out, rc) || rc != 0)
        return "";
    return trim(out);
}

UnitLock unit_lock_take(Adb& adb, const std::string& owner, std::string& holder, std::string* why)
{
    holder.clear();
    if (!owner_ok(owner)) {
        if (why)
            *why = "the owner '" + owner + "' has characters the lock does not take";
        return UnitLock::Error;
    }
    std::string out;
    int rc = -1;
    if (!adb.run(std::string("mkdir ") + kUnitLock + " 2>&1", out, rc)) {
        if (why)
            *why = adb.error();
        return UnitLock::Error;
    }
    if (rc == 0) {
        bool wrote = adb.run(write_owner(owner), out, rc);
        if (wrote && rc == 0)
            return UnitLock::Ours;
        std::string e =
            !wrote ? adb.error() : std::string("writing ") + kUnitLock + "/owner exit " + std::to_string(rc);
        if (!adb.run(std::string("rm -rf ") + kUnitLock, out, rc) || rc != 0)
            e += std::string("; ") + kUnitLock + " stays";
        if (why)
            *why = e;
        return UnitLock::Error;
    }
    if (out.find("File exists") == std::string::npos) {
        std::string e = trim(out);
        e = e.substr(0, e.find('\n'));
        if (why)
            *why = !e.empty() ? e : std::string("mkdir ") + kUnitLock + " exit " + std::to_string(rc);
        return UnitLock::Error;
    }
    holder = unit_lock_holder(adb);
    if (holder.rfind(kLockOwner, 0) != 0)
        return UnitLock::Other;
    if (!adb.run(write_owner(owner), out, rc)) {
        if (why)
            *why = adb.error();
        return UnitLock::Error;
    }
    if (rc != 0) {
        if (why)
            *why = std::string("writing ") + kUnitLock + "/owner exit " + std::to_string(rc);
        return UnitLock::Error;
    }
    return UnitLock::Ours;
}

bool unit_lock_release(Adb& adb, const std::string& owner)
{
    if (unit_lock_holder(adb) != owner)
        return false;
    std::string out;
    int rc = -1;
    return adb.run(std::string("rm -rf ") + kUnitLock, out, rc) && rc == 0;
}

}

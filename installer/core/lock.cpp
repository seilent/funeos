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
    int fd = make_dirs(data) ? ::open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644) : -1;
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

UnitLock unit_lock_take(Adb& adb, const std::string& owner, std::string& holder)
{
    holder.clear();
    if (!owner_ok(owner))
        return UnitLock::Error;
    std::string out;
    int rc = -1;
    if (!adb.run(std::string("mkdir ") + kUnitLock + " && " + write_owner(owner), out, rc))
        return UnitLock::Error;
    if (rc == 0)
        return UnitLock::Ours;
    holder = unit_lock_holder(adb);
    if (holder.rfind(kLockOwner, 0) != 0)
        return UnitLock::Other;
    if (!adb.run(write_owner(owner), out, rc) || rc != 0)
        return UnitLock::Error;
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

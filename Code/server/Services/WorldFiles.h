#pragma once

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#include <io.h>
#else
#include <unistd.h>
#endif

namespace WorldFiles
{
namespace fs = std::filesystem;

enum class Status
{
    Missing,
    Error,
    Ok
};

// The runner loads the server library; never fall back to the launcher's working directory.
inline fs::path Root() noexcept
{
#ifdef _WIN32
    std::wstring name(32768, L'\0');
    const DWORD cLength = GetModuleFileNameW(nullptr, name.data(), static_cast<DWORD>(name.size()));
    if (!cLength || cLength >= name.size())
        return {};
    name.resize(cLength);
    const fs::path cExe(name);
#else
    std::error_code error;
    const fs::path cExe = fs::read_symlink("/proc/self/exe", error);
    if (error)
        return {};
#endif
    return cExe.is_absolute() ? cExe.parent_path() : fs::path{};
}

inline Status Read(const fs::path& acPath, std::string& aText) noexcept
{
    if (acPath.empty())
        return Status::Error;
    std::error_code error;
    const fs::file_status cStatus = fs::symlink_status(acPath, error);
    if (error == std::errc::no_such_file_or_directory || (!error && cStatus.type() == fs::file_type::not_found))
        return Status::Missing;
    // A dangling link, directory or device isn't a missing ledger.
    if (error || !fs::is_regular_file(cStatus))
        return Status::Error;

#ifdef _WIN32
    std::FILE* pFile = nullptr;
    if (_wfopen_s(&pFile, acPath.c_str(), L"rb") != 0)
#else
    std::FILE* pFile = std::fopen(acPath.c_str(), "rb");
    if (!pFile)
#endif
        return Status::Error;

    std::string text;
    char buffer[8192];
    while (const size_t cRead = std::fread(buffer, 1, sizeof(buffer), pFile))
    {
        // More than twice the maximum encoded ledger. Never allocate an
        // unbounded buffer for a damaged file or mistaken restore request.
        if (text.size() + cRead > 16 * 1024 * 1024)
        {
            std::fclose(pFile);
            return Status::Error;
        }
        text.append(buffer, cRead);
    }
    const bool cComplete = std::feof(pFile) && !std::ferror(pFile);
    if (std::fclose(pFile) != 0 || !cComplete)
        return Status::Error;
    aText.swap(text);
    return Status::Ok;
}

namespace Detail
{
// Verify before publication: a failed write must not replace the last good ledger.
inline bool Publish(const fs::path& acPath, const std::string& acText, bool aReplace) noexcept
{
    fs::path temp = acPath;
    temp += ".tmp." + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
#ifdef _WIN32
    std::FILE* pFile = nullptr;
    if (_wfopen_s(&pFile, temp.c_str(), L"wbx") != 0)
#else
    std::FILE* pFile = std::fopen(temp.c_str(), "wbx");
    if (!pFile)
#endif
        return false;

    bool good = std::fwrite(acText.data(), 1, acText.size(), pFile) == acText.size() && std::fflush(pFile) == 0;
#ifdef _WIN32
    good = good && _commit(_fileno(pFile)) == 0;
#else
    good = good && ::fsync(fileno(pFile)) == 0;
#endif
    good = std::fclose(pFile) == 0 && good;
    std::string check;
    std::error_code error;
    if (good && Read(temp, check) == Status::Ok && check == acText)
    {
#ifdef _WIN32
        if (MoveFileExW(temp.c_str(), acPath.c_str(), MOVEFILE_WRITE_THROUGH | (aReplace ? MOVEFILE_REPLACE_EXISTING : 0)))
            return true;
#else
        if (aReplace)
        {
            fs::rename(temp, acPath, error);
            if (!error)
                return true;
        }
        else
        {
            // Unlike rename, link never overwrites another backup.
            fs::create_hard_link(temp, acPath, error);
            if (!error)
                return fs::remove(temp, error);
        }
#endif
    }
    fs::remove(temp, error);
    return false;
}

inline bool ValidReason(std::string_view aReason) noexcept
{
    return !aReason.empty() && aReason.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_") == std::string_view::npos;
}

// world-memory-0000000001-YYYYMMDD-HHMMSS-reason.txt. The sequence is independent
// of timestamp precision, restarts and wall clock corrections.
inline unsigned long long BackupNumber(const fs::path& acFile) noexcept
{
    const auto& native = acFile.native();
    for (const fs::path::value_type c : native)
        if (static_cast<unsigned int>(c) > 127)
            return 0;
    const std::string name(native.begin(), native.end());
    constexpr std::string_view kPrefix = "world-memory-";
    if (!name.starts_with(kPrefix) || !name.ends_with(".txt"))
        return 0;
    const std::string_view cBody(name.data() + kPrefix.size(), name.size() - kPrefix.size() - 4);
    if (cBody.size() <= 27 || !ValidReason(cBody.substr(27)))
        return 0;
    unsigned long long number = 0;
    for (size_t i = 0; i < 27; ++i)
    {
        if (i == 10 || i == 19 || i == 26)
        {
            if (cBody[i] != '-')
                return 0;
        }
        else if (cBody[i] < '0' || cBody[i] > '9')
            return 0;
        else if (i < 10)
            number = number * 10 + (cBody[i] - '0');
    }
    return number;
}
} // namespace Detail

inline bool Write(const fs::path& acPath, const std::string& acText) noexcept
{
    std::error_code error;
    const fs::file_status cStatus = fs::symlink_status(acPath, error);
    if (acPath.empty() || (error ? error != std::errc::no_such_file_or_directory : fs::exists(cStatus) && !fs::is_regular_file(cStatus)))
        return false;
    return Detail::Publish(acPath, acText, true);
}

inline bool Backup(const fs::path& acDir, const std::string& acText, const std::string& acReason) noexcept
{
    constexpr size_t kKeep = 60;
    if (acDir.empty() || !Detail::ValidReason(acReason))
        return false;
    std::error_code error;
    fs::create_directories(acDir, error);
    if (error || !fs::is_directory(fs::symlink_status(acDir, error)) || error)
        return false;

    std::vector<fs::path> files;
    unsigned long long next = 1;
    for (fs::directory_iterator it(acDir, error); !error && it != fs::directory_iterator{}; it.increment(error))
    {
        const unsigned long long cNumber = Detail::BackupNumber(it->path().filename());
        if (!cNumber)
            continue;
        if (fs::is_regular_file(it->symlink_status(error)))
        {
            files.push_back(it->path());
            next = (std::max)(next, cNumber + 1);
        }
        if (error)
            return false;
    }
    if (error || next > 9999999999ULL)
        return false;

    const std::time_t cNow = std::time(nullptr);
    std::tm utc{};
#ifdef _WIN32
    if (gmtime_s(&utc, &cNow) != 0)
#else
    if (!gmtime_r(&cNow, &utc))
#endif
        return false;
    char date[16];
    if (std::strftime(date, sizeof(date), "%Y%m%d-%H%M%S", &utc) != 15)
        return false;
    const std::string cNumber = std::to_string(next);
    const std::string cName = "world-memory-" + std::string(10 - cNumber.size(), '0') + cNumber + "-" + date + "-" + acReason + ".txt";
    if (!Detail::Publish(acDir / cName, acText, false))
        return false;

    std::sort(files.begin(), files.end());
    for (size_t i = 0; i + kKeep <= files.size(); ++i)
        if (!fs::remove(files[i], error) || error)
            return false;
    return true;
}
} // namespace WorldFiles

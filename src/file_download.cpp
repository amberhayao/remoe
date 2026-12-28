#include "file_download.h"
#include <objbase.h>
#include <algorithm>
#include <array>
#include <thread>

namespace remoe::download {
using namespace std::chrono_literals;

void Source::offer(const std::filesystem::path& path) {
    std::error_code ec;
    if (!path.is_absolute() || !std::filesystem::is_regular_file(path, ec)) return;
    const auto name = path.filename().u8string();
    name_.assign(reinterpret_cast<const char*>(name.data()), name.size());
    if (!safe_clipboard_filename(name_)) return;
    size_ = std::filesystem::file_size(path, ec);
    if (!ec) file_.open(path, std::ios::binary);
}

void Host::control(Header h, std::size_t bytes) {
    if (h.magic != kFileClipboardMagic || h.version != 1 || h.header_size != sizeof(h) ||
        bytes != sizeof(h) || h.payload_size || h.size || h.offset || !h.id) return;
    if (h.kind == Request) {
        request_ = h.id;
    } else if (request_ == h.id) {
        if (h.kind == Cancel) cancelled_ = h.id;
        if (h.kind == Accept) accepted_ = h.id;
    }
}

void Host::serve(const Pick& pick, const Send& send, const std::function<std::size_t()>& buffered,
                 const std::function<bool()>& available) {
    const auto id = request_.load();
    if (!id) return;
    struct Finish {
        std::atomic_uint32_t& request;
        std::uint32_t id;
        ~Finish() { request.compare_exchange_strong(id, 0); }
    } finish{request_, id};
    Header h{.id = id};
    auto deadline = Clock::now() + 5min;
    const auto active = [&] {
        return request_ == id && cancelled_ != id && Clock::now() < deadline && available();
    };
    const auto frame = [&](Kind kind, std::span<const std::uint8_t> data = {}) {
        h.kind = kind;
        return send(make_file_clipboard_message(h, data));
    };
    if (!active()) { frame(Failed); return; }
    if (!frame(Picking)) return;
    Source source;
    try {
        pick(source, active);
    } catch (const std::exception&) {
        frame(Failed); return;
    }
    if (!source.file_.is_open() || !active()) { frame(Failed); return; }
    h.size = source.size_;
    accepted_ = 0;
    if (!frame(Offer, {reinterpret_cast<const std::uint8_t*>(source.name_.data()), source.name_.size()})) return;
    deadline = Clock::now() + 5min;
    while (accepted_ != id && active()) std::this_thread::sleep_for(20ms);
    if (!active()) { frame(Failed); return; }

    std::array<std::uint8_t, kClipboardFileChunk> chunk;
    deadline = Clock::now() + 60s;
    while (h.offset < h.size) {
        if (!active()) { frame(Failed); return; }
        if (buffered() > kClipboardFileQueueLimit - sizeof(h) - chunk.size()) {
            std::this_thread::sleep_for(kClipboardFileActivePoll);
            continue;
        }
        const auto count = static_cast<std::size_t>((std::min<std::uint64_t>)(chunk.size(), h.size - h.offset));
        if (!source.file_.read(reinterpret_cast<char*>(chunk.data()), count) || !active()) {
            frame(Failed); return;
        }
        if (!frame(Data, {chunk.data(), count})) return;
        h.offset += count;
        deadline = Clock::now() + 60s;
    }
    frame(active() ? End : Failed);
}

Client::~Client() { disconnect(); }

void Client::disconnect() {
    std::lock_guard lock(mutex_);
    stop(L"", false);
}

void Client::stop(const wchar_t* status, bool cancel) {
    if (file_ != INVALID_HANDLE_VALUE) {
        CloseHandle(file_);
        file_ = INVALID_HANDLE_VALUE;
    }
    if (!partial_.empty()) {
        DeleteFileW(partial_.c_str());
        partial_.clear();
    }
    command_.reset();
    if (cancel) command_ = Header{.kind = Cancel, .id = id_};
    phase_ = Phase::Idle;
    status_ = status;
}

std::optional<Header> Client::take_command() {
    std::lock_guard lock(mutex_);
    auto result = command_;
    command_.reset();
    return result;
}

bool Client::prepare(const std::filesystem::path& path) {
    if (!path.is_absolute() || GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) return false;
    const auto directory = path.parent_path();
    ULARGE_INTEGER free{};
    if (!GetDiskFreeSpaceExW(directory.c_str(), &free, nullptr, nullptr) || size_ > free.QuadPart) return false;
    GUID guid{};
    wchar_t unique[40]{};
    if (FAILED(CoCreateGuid(&guid)) || !StringFromGUID2(guid, unique, 40)) return false;
    const auto temp = directory / (std::wstring(unique) + L".part");
    file_ = CreateFileW(temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file_ == INVALID_HANDLE_VALUE) return false;
    partial_ = temp;
    destination_ = path;
    return true;
}

std::wstring Client::update(bool clicked, const SaveAs& choose) {
    std::unique_lock lock(mutex_);
    if (clicked && phase_ != Phase::Idle) {
        stop(L"已取消", true);
    } else if (clicked) {
        if (!++id_) ++id_;
        command_ = Header{.kind = Request, .id = id_};
        phase_ = Phase::Waiting;
        deadline_ = Clock::now() + 10s;
    }
    if (phase_ != Phase::Idle && Clock::now() >= deadline_)
        stop(phase_ == Phase::Waiting ? L"服务端未响应，请更新 Host" : L"下载超时", true);
    if (phase_ == Phase::Offered) {
        phase_ = Phase::Saving;
        const auto id = id_;
        const auto name = name_;
        const auto size = size_;
        lock.unlock();
        const auto path = choose(name, size);
        lock.lock();
        if (phase_ == Phase::Saving && id == id_) {
            if (path.empty()) stop(L"已取消", true);
            else if (!prepare(path)) stop(L"无法新建文件，请检查重名、权限和空间", true);
            else {
                command_ = Header{.kind = Accept, .id = id_};
                phase_ = Phase::Receiving;
                deadline_ = Clock::now() + 60s;
            }
        }
    }
    switch (phase_) {
    case Phase::Waiting: return L"等待服务端响应 · 点击取消";
    case Phase::Selecting: return L"请在远端窗口选择文件 · 点击取消";
    case Phase::Saving: return L"请选择本机保存位置";
    case Phase::Receiving: {
        wchar_t progress[96]{};
        swprintf_s(progress, L"正在下载 %.1f / %.1f MiB · 点击取消", offset_ / 1048576., size_ / 1048576.);
        return progress;
    }
    default: return status_.empty() ? L"从服务端下载文件…" : L"从服务端下载文件…    " + status_;
    }
}

void Client::receive(Header h, std::span<const std::uint8_t> payload) {
    std::lock_guard lock(mutex_);
    if (phase_ == Phase::Idle || h.id != id_) return;
    if (h.magic != kFileClipboardMagic || h.version != 1 || h.header_size != sizeof(h) ||
        h.payload_size != payload.size() || payload.size() > kClipboardFileChunk || h.offset > h.size) {
        stop(L"无效下载消息", true); return;
    }
    if (h.kind == Failed) { stop(L"服务端已取消或无法读取文件", false); return; }
    if (h.kind == Picking && phase_ == Phase::Waiting && payload.empty() && !h.size) {
        phase_ = Phase::Selecting;
        deadline_ = Clock::now() + 5min;
        return;
    }
    if (h.kind == Offer && phase_ == Phase::Selecting && !h.offset && !payload.empty()) {
        const std::string_view name(reinterpret_cast<const char*>(payload.data()), payload.size());
        if (!safe_clipboard_filename(name)) { stop(L"无效文件名", true); return; }
        wchar_t wide[241]{};
        if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, name.data(), static_cast<int>(name.size()), wide, 240)) {
            stop(L"无效文件名", true); return;
        }
        name_ = wide;
        size_ = h.size;
        offset_ = 0;
        phase_ = Phase::Offered;
        deadline_ = Clock::now() + 5min;
        return;
    }
    if (phase_ != Phase::Receiving || h.size != size_ || h.offset != offset_) {
        stop(L"下载顺序错误", true); return;
    }
    if (h.kind == Data && !payload.empty() && payload.size() <= size_ - offset_) {
        DWORD written = 0;
        if (!WriteFile(file_, payload.data(), static_cast<DWORD>(payload.size()), &written, nullptr) ||
            written != payload.size()) { stop(L"写入失败，请检查磁盘空间", true); return; }
        offset_ += written;
        deadline_ = Clock::now() + 60s;
        return;
    }
    if (h.kind != End || !payload.empty() || offset_ != size_) { stop(L"下载不完整", true); return; }
    const bool flushed = FlushFileBuffers(file_) != FALSE;
    CloseHandle(file_);
    file_ = INVALID_HANDLE_VALUE;
    // Same-directory rename, never replace a file created during the transfer.
    if (!flushed || !MoveFileW(partial_.c_str(), destination_.c_str())) {
        stop(L"保存失败，请检查同名文件和磁盘空间", false); return;
    }
    partial_.clear();
    stop(L"下载完成", false);
}
} // namespace remoe::download

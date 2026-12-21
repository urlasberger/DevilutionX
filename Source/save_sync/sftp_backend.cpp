#include "save_sync/sftp_backend.hpp"

#include <algorithm>
#include <chrono>
#include <thread>

#include <asio.hpp>
#include <libssh2.h>
#include <libssh2_sftp.h>

namespace devilution::save_sync {
namespace {

using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;
using asio::ip::tcp;

class SftpBackend final : public Backend {
public:
	SftpBackend(const Settings &settings, const std::atomic<bool> &cancel)
	    : settings_(settings)
	    , cancel_(cancel)
	    , socket_(context_)
	    , deadline_(Clock::now() + 120s)
	{
	}

	~SftpBackend() override
	{
		// Try to release protocol resources with a bounded cleanup deadline,
		// then close the transport even when the server stopped responding.
		cleaning_ = true;
		deadline_ = Clock::now() + 2s;
		if (sftp_ != nullptr)
			Retry([&] { return libssh2_sftp_shutdown(sftp_); });
		if (session_ != nullptr)
			Retry([&] { return libssh2_session_disconnect(session_, "Save synchronization complete"); });
		asio::error_code ec;
		socket_.close(ec);
		if (session_ != nullptr) {
			libssh2_session_set_blocking(session_, 1);
			libssh2_session_set_timeout(session_, 1000);
			libssh2_session_free(session_);
		}
	}

	Status Connect()
	{
		static const int initialized = libssh2_init(0);
		if (initialized != 0)
			return Status::ServerError;

		tcp::resolver resolver(context_);
		asio::error_code error = asio::error::would_block;
		tcp::resolver::results_type endpoints;
		resolver.async_resolve(settings_.host, std::to_string(settings_.port),
		    [&](const asio::error_code &ec, tcp::resolver::results_type results) {
			    error = ec;
			    endpoints = std::move(results);
		    });
		const auto connectDeadline = Clock::now() + 10s;
		while (error == asio::error::would_block && !Stopped() && Clock::now() < connectDeadline) {
			context_.restart();
			context_.run_for(25ms);
		}
		if (error == asio::error::would_block) {
			resolver.cancel();
			context_.restart();
			context_.run();
			return Failure();
		}
		if (error)
			return Failure();

		error = asio::error::would_block;
		asio::async_connect(socket_, endpoints, [&](const asio::error_code &ec, const tcp::endpoint &) {
			error = ec;
		});
		while (error == asio::error::would_block && !Stopped() && Clock::now() < connectDeadline) {
			context_.restart();
			context_.run_for(25ms);
		}
		if (error == asio::error::would_block) {
			socket_.close(error);
			context_.restart();
			context_.run();
			return Failure();
		}
		if (error || Stopped())
			return Failure();
		socket_.non_blocking(true, error);
		if (error)
			return Failure();
		session_ = libssh2_session_init();
		if (session_ == nullptr)
			return Failure();
		libssh2_session_set_blocking(session_, 0);
		if (Retry([&] { return libssh2_session_handshake(session_, socket_.native_handle()); }) != 0)
			return Failure();

		// Never send credentials until the configured host key is verified.
		size_t keyLength = 0;
		int keyType = 0;
		const char *key = libssh2_session_hostkey(session_, &keyLength, &keyType);
		if (key == nullptr || Hash(std::string_view(key, keyLength)) != settings_.hostKey)
			return Status::HostKeyMismatch;

		int authenticated;
		if (settings_.privateKey.empty()) {
			authenticated = Retry([&] {
				return libssh2_userauth_password_ex(session_, settings_.username.c_str(),
				    static_cast<unsigned int>(settings_.username.size()), settings_.password.c_str(),
				    static_cast<unsigned int>(settings_.password.size()), nullptr);
			});
		} else {
			authenticated = Retry([&] {
				return libssh2_userauth_publickey_fromfile_ex(session_, settings_.username.c_str(),
				    static_cast<unsigned int>(settings_.username.size()), nullptr,
				    settings_.privateKey.c_str(), settings_.password.c_str());
			});
		}
		if (authenticated != 0)
			return Stopped() ? Failure() : Status::AuthenticationFailed;
		sftp_ = RetryPointer([&] { return libssh2_sftp_init(session_); });
		return sftp_ != nullptr ? Status::Success : Failure();
	}

	Status Lock() override
	{
		const auto path = Path("sync-lock");
		const int result = Retry([&] {
			return libssh2_sftp_mkdir_ex(sftp_, path.c_str(), static_cast<unsigned int>(path.size()), 0700);
		});
		if (result == 0)
			return Status::Success;
		// SFTP v3 servers may return generic FAILURE for an existing directory.
		return Stopped() ? Failure() : Status::Locked;
	}

	bool Unlock() override
	{
		// Even on cancellation, try to clean our own temporary file and lock.
		cleaning_ = true;
		deadline_ = Clock::now() + 3s;
		const auto temp = Path("sync-lock/upload");
		Retry([&] { return libssh2_sftp_unlink_ex(sftp_, temp.c_str(), static_cast<unsigned int>(temp.size())); });
		const auto lock = Path("sync-lock");
		return Retry([&] { return libssh2_sftp_rmdir_ex(sftp_, lock.c_str(), static_cast<unsigned int>(lock.size())); }) == 0;
	}

	bool List(std::vector<std::string> &names) override
	{
		const auto handle = RetryPointer([&] {
			return libssh2_sftp_open_ex(sftp_, settings_.directory.c_str(),
			    static_cast<unsigned int>(settings_.directory.size()), 0, 0, LIBSSH2_SFTP_OPENDIR);
		});
		if (handle == nullptr)
			return false;
		char buffer[1024];
		bool success = true;
		while (true) {
			LIBSSH2_SFTP_ATTRIBUTES attributes {};
			const auto len = Retry([&] { return libssh2_sftp_readdir_ex(handle, buffer, sizeof(buffer), nullptr, 0, &attributes); });
			if (len == 0)
				break;
			if (len < 0 || static_cast<size_t>(len) >= sizeof(buffer) || names.size() >= 100000) {
				success = false;
				break;
			}
			names.emplace_back(buffer, static_cast<size_t>(len));
		}
		return Close(handle) && success;
	}

	bool Read(const std::string &name, std::string &bytes) override
	{
		const auto path = Path(name);
		// Reject symlinks and oversized files before opening them.
		LIBSSH2_SFTP_ATTRIBUTES attributes {};
		if (Retry([&] {
			    return libssh2_sftp_stat_ex(sftp_, path.c_str(), static_cast<unsigned int>(path.size()), LIBSSH2_SFTP_LSTAT, &attributes);
		    }) != 0
		    || !(attributes.flags & LIBSSH2_SFTP_ATTR_PERMISSIONS)
		    || !LIBSSH2_SFTP_S_ISREG(attributes.permissions)
		    || !(attributes.flags & LIBSSH2_SFTP_ATTR_SIZE) || attributes.filesize > MaxSnapshotSize)
			return false;
		const auto handle = Open(path, LIBSSH2_FXF_READ);
		if (handle == nullptr)
			return false;
		bytes.clear();
		char buffer[32 * 1024];
		bool success = true;
		while (true) {
			const auto len = Retry([&] { return libssh2_sftp_read(handle, buffer, sizeof(buffer)); });
			if (len == 0)
				break;
			if (len < 0 || bytes.size() + static_cast<size_t>(len) > MaxSnapshotSize) {
				success = false;
				break;
			}
			bytes.append(buffer, static_cast<size_t>(len));
		}
		return Close(handle) && success && bytes.size() == attributes.filesize;
	}

	bool Publish(const std::string &name, std::string_view bytes) override
	{
		const auto temp = Path("sync-lock/upload");
		const auto handle = Open(temp, LIBSSH2_FXF_WRITE | LIBSSH2_FXF_CREAT | LIBSSH2_FXF_EXCL);
		if (handle == nullptr)
			return false;
		const auto expectedHash = Hash(bytes);
		bool success = true;
		while (!bytes.empty()) {
			const auto len = Retry([&] { return libssh2_sftp_write(handle, bytes.data(), std::min<size_t>(bytes.size(), 32 * 1024)); });
			if (len <= 0) {
				success = false;
				break;
			}
			bytes.remove_prefix(static_cast<size_t>(len));
		}
		if (!Close(handle) || !success)
			return false;
		std::string check;
		if (!Read("sync-lock/upload", check) || Hash(check) != expectedHash)
			return false;
		const auto final = Path(name);
		// Same filesystem, destination does not exist. Never request overwrite.
		return Retry([&] {
			return libssh2_sftp_rename_ex(sftp_, temp.c_str(), static_cast<unsigned int>(temp.size()),
			    final.c_str(), static_cast<unsigned int>(final.size()), 0);
		}) == 0;
	}

private:
	bool Stopped() const
	{
		return (!cleaning_ && cancel_.load()) || Clock::now() >= deadline_;
	}

	Status Failure() const
	{
		return cancel_.load() ? Status::Cancelled : Status::ServerError;
	}

	template <typename F>
	auto Retry(F &&call) -> decltype(call())
	{
		while (!Stopped()) {
			const auto result = call();
			if (result != LIBSSH2_ERROR_EAGAIN)
				return result;
			std::this_thread::sleep_for(10ms);
		}
		return static_cast<decltype(call())>(LIBSSH2_ERROR_TIMEOUT);
	}

	template <typename F>
	auto RetryPointer(F &&call) -> decltype(call())
	{
		while (!Stopped()) {
			auto *result = call();
			if (result != nullptr || libssh2_session_last_errno(session_) != LIBSSH2_ERROR_EAGAIN)
				return result;
			std::this_thread::sleep_for(10ms);
		}
		return nullptr;
	}

	std::string Path(std::string_view name) const
	{
		return settings_.directory + (settings_.directory.back() == '/' ? "" : "/") + std::string(name);
	}

	LIBSSH2_SFTP_HANDLE *Open(const std::string &path, unsigned long flags)
	{
		return RetryPointer([&] {
			return libssh2_sftp_open_ex(sftp_, path.c_str(), static_cast<unsigned int>(path.size()), flags, 0600, LIBSSH2_SFTP_OPENFILE);
		});
	}

	bool Close(LIBSSH2_SFTP_HANDLE *handle)
	{
		return Retry([&] { return libssh2_sftp_close_handle(handle); }) == 0;
	}

	const Settings &settings_;
	const std::atomic<bool> &cancel_;
	asio::io_context context_;
	tcp::socket socket_;
	Clock::time_point deadline_;
	bool cleaning_ = false;
	LIBSSH2_SESSION *session_ = nullptr;
	LIBSSH2_SFTP *sftp_ = nullptr;
};

} // namespace

bool ValidSettings(const Settings &settings)
{
	const auto safeText = [](std::string_view value) {
		return std::none_of(value.begin(), value.end(), [](unsigned char ch) { return ch < 32 || ch == 127; });
	};
	return safeText(settings.host) && safeText(settings.username) && safeText(settings.directory) && safeText(settings.privateKey)
	    && !settings.host.empty() && settings.host.size() <= 255 && settings.port != 0
	    && !settings.username.empty() && settings.username.size() <= 255
	    && !settings.directory.empty() && settings.directory.size() <= 1024 && settings.privateKey.size() <= 1024
	    && settings.hostKey.size() == 64
	    && std::all_of(settings.hostKey.begin(), settings.hostKey.end(), [](char c) {
		    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
	    });
}

std::string EndpointId(const Settings &settings)
{
	return Hash(settings.host + "\n" + std::to_string(settings.port) + "\n" + settings.username + "\n" + settings.directory + "\n" + settings.hostKey);
}

Result RunSftp(const Settings &settings, const Files &local, const std::optional<Baseline> &baseline,
    bool upload, bool download, bool testOnly, const std::atomic<bool> &cancel)
{
	if (cancel.load())
		return { Status::Cancelled, {}, {} };
	if (!ValidSettings(settings))
		return { Status::ConfigurationError, {}, {} };
	SftpBackend backend(settings, cancel);
	const Status connected = backend.Connect();
	if (connected != Status::Success)
		return { connected, {}, {} };
	if (testOnly) {
		std::vector<std::string> names;
		return { backend.List(names) ? Status::Success : Status::ServerError, {}, {} };
	}
	auto result = Synchronize(backend, local, baseline, upload, download);
	if (cancel.load())
		return { Status::Cancelled, {}, {} };
	return result;
}

} // namespace devilution::save_sync

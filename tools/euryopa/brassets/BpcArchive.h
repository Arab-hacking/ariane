#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace brassets {

static const std::size_t BPC_MAX_NAME = 512;
static const std::uint64_t BPC_MAX_ENTRY = 512ull * 1024ull * 1024ull;

struct ArchiveEntry {
	std::string name;
	std::uint64_t localHeaderOffset = 0;
	std::uint64_t compressedSize = 0;
	std::uint64_t uncompressedSize = 0;
	std::uint32_t crc32 = 0;
	std::uint16_t method = 0;
	std::uint16_t flags = 0;
	bool directory = false;
};

class BpcArchive {
public:
	BpcArchive();
	~BpcArchive();
	BpcArchive(const BpcArchive&) = delete;
	BpcArchive &operator=(const BpcArchive&) = delete;

	bool Open(const std::string &path, bool allowCommonXor, std::string *error = nullptr);
	void Close();
	bool IsOpen() const { return opened_; }
	bool IsXorEncrypted() const { return xor_; }
	const std::string &Path() const { return path_; }
	std::uint64_t FileSize() const { return fileSize_; }
	const std::vector<ArchiveEntry> &Entries() const { return entries_; }

	int Find(const std::string &name) const;
	bool Extract(std::size_t index, std::vector<std::uint8_t> &out, std::string *error = nullptr) const;
	bool Extract(const std::string &name, std::vector<std::uint8_t> &out, std::string *error = nullptr) const;
	void SortCatalogueLikeClient();

	static void ApplyCommonXor(std::uint64_t offset, std::uint8_t *data, std::size_t size);
	static std::string NormalizePath(const std::string &path);

private:
	bool ReadRawAt(std::uint64_t offset, void *dst, std::size_t size) const;
	bool ReadAt(std::uint64_t offset, void *dst, std::size_t size) const;
	bool Fail(std::string *error, const std::string &message) const;

	std::string path_;
	bool opened_;
	bool xor_;
	int fd_;
	void *file_;
	void *lock_;
	std::uint64_t fileSize_;
	std::vector<ArchiveEntry> entries_;
};

} // namespace brassets

#include "BpcArchive.h"

#include <cstdio>
#include <cstring>
#include <cctype>
#include <algorithm>
#include <array>
#include <mutex>
#if defined(_WIN32)
#include <windows.h>
#else
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif
#if defined(__has_include)
#if (defined(ANDROID) && __has_include(<zlib.h>)) || (defined(REVC_USE_ZLIB) && __has_include(<zlib.h>))
#define CUSTOMZIP_HAVE_ZLIB 1
#include <zlib.h>
#endif
#elif defined(ANDROID) || defined(REVC_USE_ZLIB)
#define CUSTOMZIP_HAVE_ZLIB 1
#include <zlib.h>
#endif

#ifndef CUSTOMZIP_HAVE_ZLIB
// DEFLATE (RFC 1951) decompressor. Small and self contained: the archives are
// read from the game process, so no external dependency is wanted here.

namespace customzip_deflate {

struct BitReader
{
	const std::uint8_t *data;
	std::uint32_t size;
	std::uint32_t pos;
	std::uint32_t buf;
	int cnt;

	void Init(const std::uint8_t *d, std::uint32_t n) { data = d; size = n; pos = 0; buf = 0; cnt = 0; }
	bool Fill(int n)
	{
		while(cnt < n){
			if(pos >= size) return false;
			buf |= (std::uint32_t)data[pos++] << cnt;
			cnt += 8;
		}
		return true;
	}
	std::uint32_t Get(int n)
	{
		if(n == 0) return 0;
		if(!Fill(n)){ cnt = 0; buf = 0; return 0; }
		std::uint32_t v = buf & ((1u << n) - 1);
		buf >>= n; cnt -= n;
		return v;
	}
	int Align(void)
	{
		int r = cnt & 7;
		if(r){ buf >>= r; cnt -= r; }
		return r;
	}
};

// canonical Huffman code, decoded bit by bit (files are small, simplicity wins)
struct Huffman
{
	std::uint16_t counts[16];
	std::uint16_t symbols[288];

	void Build(const std::uint8_t *lengths, int n)
	{
		int i, l;
		std::uint16_t offs[16];
		for(i = 0; i < 16; i++) counts[i] = 0;
		for(i = 0; i < n; i++) counts[lengths[i]]++;
		counts[0] = 0;
		offs[1] = 0;
		for(l = 1; l < 15; l++) offs[l+1] = offs[l] + counts[l];
		for(i = 0; i < n; i++) if(lengths[i]) symbols[offs[lengths[i]]++] = (std::uint16_t)i;
	}

	int Decode(BitReader &br) const
	{
		int code = 0, first = 0, index = 0, len;
		for(len = 1; len <= 15; len++){
			code |= (int)br.Get(1);
			int count = counts[len];
			if(code >= first && code - first < count && index + code - first < 288)
				return symbols[index + (code - first)];
			index += count;
			first = (first + count) << 1;
			code <<= 1;
		}
		return -1;
	}
};

static const std::uint16_t lenBase[29] = {
	3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
	35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258
};
static const std::uint8_t lenExtra[29] = {
	0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
	3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0
};
static const std::uint16_t distBase[30] = {
	1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129,
	193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577
};
static const std::uint8_t distExtra[30] = {
	0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6,
	7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13
};

static void
FixedTables(Huffman &lit, Huffman &dist)
{
	std::uint8_t lengths[288];
	int i;
	for(i = 0; i < 144; i++) lengths[i] = 8;
	for(; i < 256; i++) lengths[i] = 9;
	for(; i < 280; i++) lengths[i] = 7;
	for(; i < 288; i++) lengths[i] = 8;
	lit.Build(lengths, 288);
	for(i = 0; i < 30; i++) lengths[i] = 5;
	dist.Build(lengths, 30);
}

static bool
Codes(BitReader &br, Huffman &lit, Huffman &dist)
{
	static const std::uint8_t order[19] = { 16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15 };
	std::uint8_t lengths[320];
	int nlen, i;

	nlen = (int)br.Get(5) + 257;
	int ndist = (int)br.Get(5) + 1;
	int ncode = (int)br.Get(4) + 4;
	if(nlen > 286 || ndist > 30) return false;

	for(i = 0; i < 19; i++) lengths[i] = 0;
	for(i = 0; i < ncode; i++) lengths[order[i]] = (std::uint8_t)br.Get(3);
	Huffman codelen;
	codelen.Build(lengths, 19);

	i = 0;
	while(i < nlen + ndist){
		int sym = codelen.Decode(br);
		if(sym < 0) return false;
		if(sym < 16){
			lengths[i++] = (std::uint8_t)sym;
		}else{
			int len = 0, rep;
			if(sym == 16){
				if(i == 0) return false;
				len = lengths[i-1];
				rep = 3 + (int)br.Get(2);
			}else if(sym == 17){
				rep = 3 + (int)br.Get(3);
			}else{
				rep = 11 + (int)br.Get(7);
			}
			if(i + rep > nlen + ndist) return false;
			while(rep--) lengths[i++] = (std::uint8_t)len;
		}
	}
	if(lengths[256] == 0) return false;	// no end of block code
	lit.Build(lengths, nlen);
	dist.Build(lengths + nlen, ndist);
	return true;
}

} // namespace customzip_deflate
#endif // !CUSTOMZIP_HAVE_ZLIB

std::int32_t
InflateRaw(const std::uint8_t *src, std::uint32_t srcSize, std::uint8_t *dst, std::uint32_t dstSize)
{
#ifdef CUSTOMZIP_HAVE_ZLIB
	if(dstSize == 0)
		return srcSize == 0 ? 0 : -1;
	z_stream zs;
	memset(&zs, 0, sizeof(zs));
	zs.next_in = const_cast<Bytef*>(reinterpret_cast<const Bytef*>(src));
	zs.avail_in = srcSize;
	zs.next_out = reinterpret_cast<Bytef*>(dst);
	zs.avail_out = dstSize;
	if(inflateInit2(&zs, -MAX_WBITS) != Z_OK)
		return -1;
	int ret = inflate(&zs, Z_FINISH);
	std::uint32_t produced = (std::uint32_t)zs.total_out;
	inflateEnd(&zs);
	if(ret != Z_STREAM_END && !(ret == Z_OK && zs.avail_out == 0 && zs.avail_in == 0))
		return -1;
	return (std::int32_t)produced;
#else
	using namespace customzip_deflate;

	BitReader br;
	Huffman fixedLit, fixedDist, lit, dist;
	bool fixedReady = false;
	std::uint32_t out = 0;

	br.Init(src, srcSize);
	for(;;){
		int last = (int)br.Get(1);
		int type = (int)br.Get(2);
		if(type == 0){
			br.Align();
			if(br.pos + 4 > br.size) return -1;
			std::uint32_t len = (std::uint32_t)br.data[br.pos] | ((std::uint32_t)br.data[br.pos+1] << 8);
			br.pos += 4;
			if(len > br.size - br.pos || len > dstSize - out) return -1;
			memcpy(dst + out, br.data + br.pos, len);
			br.pos += len;
			out += len;
		}else{
			if(type == 1){
				if(!fixedReady){ FixedTables(fixedLit, fixedDist); fixedReady = true; }
				lit = fixedLit; dist = fixedDist;
			}else if(type == 2){
				if(!Codes(br, lit, dist)) return -1;
			}else{
				return -1;	// reserved
			}
			for(;;){
				int sym = lit.Decode(br);
				if(sym < 0) return -1;
				if(sym < 256){
					if(out >= dstSize) return -1;
					dst[out++] = (std::uint8_t)sym;
				}else if(sym == 256){
					break;
				}else{
					sym -= 257;
					if(sym >= 29) return -1;
					std::uint32_t length = lenBase[sym] + br.Get(lenExtra[sym]);
					int dsym = dist.Decode(br);
					if(dsym < 0 || dsym >= 30) return -1;
					std::uint32_t distance = distBase[dsym] + br.Get(distExtra[dsym]);
					if(distance > out || length > dstSize - out) return -1;
					std::uint32_t from = out - distance;
					while(length--) dst[out++] = dst[from++];
				}
			}
		}
		if(last) break;
	}
	return (std::int32_t)out;
#endif
}

namespace brassets {

static std::uint16_t U16(const std::uint8_t *p)
{
	return (std::uint16_t)(p[0] | ((std::uint16_t)p[1] << 8));
}

static std::uint32_t U32(const std::uint8_t *p)
{
	return (std::uint32_t)p[0] | ((std::uint32_t)p[1] << 8) |
	       ((std::uint32_t)p[2] << 16) | ((std::uint32_t)p[3] << 24);
}

static std::uint64_t U64(const std::uint8_t *p)
{
	return U32(p) | ((std::uint64_t)U32(p + 4) << 32);
}

static std::uint32_t Crc32(const std::uint8_t *data, std::size_t size)
{
	static const std::array<std::uint32_t, 256> table = [] {
		std::array<std::uint32_t, 256> result = {};
		for(std::uint32_t i = 0; i < 256; ++i){
			std::uint32_t c = i;
			for(int k = 0; k < 8; ++k)
				c = (c & 1u) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
			result[i] = c;
		}
		return result;
	}();
	std::uint32_t c = 0xFFFFFFFFu;
	for(std::size_t i = 0; i < size; ++i)
		c = table[(c ^ data[i]) & 0xFFu] ^ (c >> 8);
	return c ^ 0xFFFFFFFFu;
}

BpcArchive::BpcArchive()
 : opened_(false), xor_(false), fd_(-1), file_(nullptr), lock_(new std::mutex), fileSize_(0)
{
}

BpcArchive::~BpcArchive()
{
	Close();
	delete (std::mutex*)lock_;
	lock_ = nullptr;
}

bool BpcArchive::Fail(std::string *error, const std::string &message) const
{
	if(error) *error = message;
	return false;
}

void BpcArchive::Close()
{
	if(file_){
		std::fclose((FILE*)file_);
		file_ = nullptr;
	}
	path_.clear();
	entries_.clear();
	opened_ = false;
	xor_ = false;
	fileSize_ = 0;
}

void BpcArchive::ApplyCommonXor(std::uint64_t offset, std::uint8_t *data, std::size_t size)
{
	static const std::uint8_t key[20] = {
		'1','c','K','1','a','5','U','F','2','t','U','8','*','G','2','l','W','#','&','%'
	};
	if(!data) return;
	std::size_t k = (std::size_t)(offset % 20u);
	for(std::size_t i = 0; i < size; ++i){
		data[i] ^= key[k];
		if(++k == 20) k = 0;
	}
}

bool BpcArchive::ReadRawAt(std::uint64_t offset, void *dst, std::size_t size) const
{
	if(size == 0) return true;
	if(!file_ || !dst || offset > fileSize_ || size > fileSize_ - offset)
		return false;
	std::lock_guard<std::mutex> guard(*(std::mutex*)lock_);
	FILE *f = (FILE*)file_;
#if defined(_WIN32)
	if(_fseeki64(f, (std::int64_t)offset, SEEK_SET) != 0) return false;
#else
	if(fseeko(f, (off_t)offset, SEEK_SET) != 0) return false;
#endif
	return std::fread(dst, 1, size, f) == size;
}

bool BpcArchive::ReadAt(std::uint64_t offset, void *dst, std::size_t size) const
{
	if(!ReadRawAt(offset, dst, size)) return false;
	if(xor_) ApplyCommonXor(offset, (std::uint8_t*)dst, size);
	return true;
}

static bool IsSafeEntryName(const std::string &name)
{
	if(name.empty() || name[0] == '/' || name[0] == '\\' || name.find(':') != std::string::npos)
		return false;
	std::string normalized = BpcArchive::NormalizePath(name);
	std::size_t start = 0;
	while(start <= normalized.size()){
		std::size_t end = normalized.find('/', start);
		std::string component = normalized.substr(start, end == std::string::npos ? normalized.size() - start : end - start);
		if(component.empty() || component == "." || component == "..") return false;
		for(char c : component) if((unsigned char)c < 0x20u) return false;
		if(end == std::string::npos) break;
		start = end + 1;
		if(start == normalized.size()) break; // A final slash marks a directory.
	}
	return !normalized.empty();
}

std::string BpcArchive::NormalizePath(const std::string &path)
{
	std::string out;
	out.reserve(path.size());
	for(char raw : path){
		unsigned char c = (unsigned char)raw;
		if(c == '\\') c = '/';
		if(c >= 'A' && c <= 'Z') c = (unsigned char)(c + ('a' - 'A'));
		if(c == '/' && (out.empty() || out.back() == '/')) continue;
		out.push_back((char)c);
	}
	while(!out.empty() && out.front() == '/') out.erase(out.begin());
	return out;
}

bool BpcArchive::Open(const std::string &path, bool allowCommonXor, std::string *error)
{
	Close();
	path_ = path;
	FILE *f = std::fopen(path.c_str(), "rb");
	if(!f) return Fail(error, "cannot open archive: " + path);
#if defined(_WIN32)
	if(_fseeki64(f, 0, SEEK_END) != 0){ std::fclose(f); return Fail(error, "cannot seek archive"); }
	std::int64_t end = _ftelli64(f);
#else
	if(fseeko(f, 0, SEEK_END) != 0){ std::fclose(f); return Fail(error, "cannot seek archive"); }
	off_t end = ftello(f);
#endif
	if(end < 22){ std::fclose(f); return Fail(error, "archive is smaller than ZIP EOCD"); }
	file_ = f;
	fileSize_ = (std::uint64_t)end;

	std::size_t tailSize = (std::size_t)std::min<std::uint64_t>(fileSize_, 65535u + 22u + 20u + 56u);
	std::uint64_t tailOffset = fileSize_ - tailSize;
	std::vector<std::uint8_t> tail(tailSize);
	if(!ReadRawAt(tailOffset, tail.data(), tail.size())){ Close(); return Fail(error, "cannot read ZIP tail"); }

	auto locate = [&]() -> std::size_t {
		for(std::size_t pos = tail.size() - 22 + 1; pos-- > 0; ){
			if(U32(tail.data() + pos) != 0x06054B50u) continue;
			std::uint16_t comment = U16(tail.data() + pos + 20);
			if(pos + 22u + comment == tail.size()) return pos;
		}
		return std::string::npos;
	};
	std::size_t eocd = locate();
	if(eocd == std::string::npos && allowCommonXor){
		ApplyCommonXor(tailOffset, tail.data(), tail.size());
		eocd = locate();
		if(eocd != std::string::npos) xor_ = true;
	}
	if(eocd == std::string::npos){ Close(); return Fail(error, "missing ZIP end-of-central-directory record"); }
	if(U16(tail.data() + eocd + 4) != 0 || U16(tail.data() + eocd + 6) != 0){
		Close(); return Fail(error, "multi-disk ZIP archives are unsupported");
	}

	std::uint64_t count = U16(tail.data() + eocd + 10);
	std::uint64_t cdSize = U32(tail.data() + eocd + 12);
	std::uint64_t cdOffset = U32(tail.data() + eocd + 16);
	std::uint64_t eocdFileOffset = tailOffset + eocd;
	if(count == 0xFFFFu || cdSize == 0xFFFFFFFFu || cdOffset == 0xFFFFFFFFu){
		if(eocdFileOffset < 20){ Close(); return Fail(error, "missing ZIP64 locator"); }
		std::uint8_t locator[20], record[56];
		if(!ReadAt(eocdFileOffset - 20, locator, sizeof(locator)) || U32(locator) != 0x07064B50u){
			Close(); return Fail(error, "invalid ZIP64 locator");
		}
		std::uint64_t recordOffset = U64(locator + 8);
		if(recordOffset > fileSize_ || sizeof(record) > fileSize_ - recordOffset ||
		   !ReadAt(recordOffset, record, sizeof(record)) || U32(record) != 0x06064B50u){
			Close(); return Fail(error, "invalid ZIP64 EOCD record");
		}
		count = U64(record + 32);
		cdSize = U64(record + 40);
		cdOffset = U64(record + 48);
	}
	if(count == 0 || count > 1000000u){ Close(); return Fail(error, "unreasonable ZIP entry count"); }
	if(cdSize > 256ull * 1024ull * 1024ull || cdOffset > fileSize_ || cdSize > fileSize_ - cdOffset){
		Close(); return Fail(error, "central directory is outside archive bounds");
	}
	std::vector<std::uint8_t> cd((std::size_t)cdSize);
	if(!ReadAt(cdOffset, cd.data(), cd.size())){ Close(); return Fail(error, "cannot read central directory"); }

	entries_.reserve((std::size_t)count);
	std::size_t pos = 0;
	for(std::uint64_t i = 0; i < count; ++i){
		if(pos + 46 > cd.size() || U32(cd.data() + pos) != 0x02014B50u){
			Close(); return Fail(error, "truncated or invalid central-directory entry");
		}
		const std::uint8_t *h = cd.data() + pos;
		std::uint16_t nameLen = U16(h + 28), extraLen = U16(h + 30), commentLen = U16(h + 32);
		std::size_t recordSize = 46u + nameLen + extraLen + commentLen;
		if(recordSize > cd.size() - pos){ Close(); return Fail(error, "central-directory record exceeds directory bounds"); }
		if(nameLen == 0 || nameLen >= BPC_MAX_NAME || std::memchr(h + 46, 0, nameLen)){
			Close(); return Fail(error, "archive contains an invalid entry name");
		}
		ArchiveEntry entry;
		entry.name.assign((const char*)h + 46, nameLen);
		if(!IsSafeEntryName(entry.name)){
			Close(); return Fail(error, "archive contains an unsafe entry path: " + entry.name);
		}
		entry.flags = U16(h + 8);
		entry.method = U16(h + 10);
		entry.crc32 = U32(h + 16);
		entry.compressedSize = U32(h + 20);
		entry.uncompressedSize = U32(h + 24);
		entry.localHeaderOffset = U32(h + 42);
		entry.directory = !entry.name.empty() && (entry.name.back() == '/' || entry.name.back() == '\\');
		if(entry.flags & 1u){ Close(); return Fail(error, "encrypted ZIP entries are unsupported: " + entry.name); }
		if(entry.method != 0 && entry.method != 8){ Close(); return Fail(error, "unsupported ZIP compression method in " + entry.name); }

		if(entry.compressedSize == 0xFFFFFFFFu || entry.uncompressedSize == 0xFFFFFFFFu || entry.localHeaderOffset == 0xFFFFFFFFu){
			std::size_t x = pos + 46u + nameLen, xend = x + extraLen;
			bool found = false;
			while(x + 4 <= xend){
				std::uint16_t id = U16(cd.data() + x), len = U16(cd.data() + x + 2);
				x += 4;
				if(len > xend - x) break;
				if(id == 1){
					std::size_t q = x;
					if(entry.uncompressedSize == 0xFFFFFFFFu){ if(q + 8 > x + len) break; entry.uncompressedSize = U64(cd.data() + q); q += 8; }
					if(entry.compressedSize == 0xFFFFFFFFu){ if(q + 8 > x + len) break; entry.compressedSize = U64(cd.data() + q); q += 8; }
					if(entry.localHeaderOffset == 0xFFFFFFFFu){ if(q + 8 > x + len) break; entry.localHeaderOffset = U64(cd.data() + q); }
					found = true;
					break;
				}
				x += len;
			}
			if(!found){ Close(); return Fail(error, "missing ZIP64 extra data for " + entry.name); }
		}
		if(entry.uncompressedSize > BPC_MAX_ENTRY || entry.compressedSize > BPC_MAX_ENTRY + 1024u * 1024u){
			Close(); return Fail(error, "entry exceeds safety limit: " + entry.name);
		}
		entries_.push_back(entry);
		pos += recordSize;
	}
	opened_ = true;
	return true;
}

int BpcArchive::Find(const std::string &name) const
{
	std::string wanted = NormalizePath(name);
	for(std::size_t i = 0; i < entries_.size(); ++i)
		if(NormalizePath(entries_[i].name) == wanted) return (int)i;
	return -1;
}

bool BpcArchive::Extract(const std::string &name, std::vector<std::uint8_t> &out, std::string *error) const
{
	int index = Find(name);
	if(index < 0){ out.clear(); return Fail(error, "entry not found: " + name); }
	return Extract((std::size_t)index, out, error);
}

bool BpcArchive::Extract(std::size_t index, std::vector<std::uint8_t> &out, std::string *error) const
{
	out.clear();
	if(!opened_ || index >= entries_.size()) return Fail(error, "invalid archive entry index");
	const ArchiveEntry &entry = entries_[index];
	if(entry.directory) return true;
	std::uint8_t local[30];
	if(!ReadAt(entry.localHeaderOffset, local, sizeof(local)) || U32(local) != 0x04034B50u)
		return Fail(error, "invalid local header for " + entry.name);
	std::uint64_t dataOffset = entry.localHeaderOffset + 30u + U16(local + 26) + U16(local + 28);
	if(dataOffset > fileSize_ || entry.compressedSize > fileSize_ - dataOffset)
		return Fail(error, "entry payload exceeds archive bounds: " + entry.name);
	std::vector<std::uint8_t> compressed((std::size_t)entry.compressedSize);
	if(!ReadAt(dataOffset, compressed.data(), compressed.size())) return Fail(error, "cannot read entry payload: " + entry.name);
	out.resize((std::size_t)entry.uncompressedSize);
	bool ok = false;
	if(entry.method == 0){
		ok = entry.compressedSize == entry.uncompressedSize;
		if(ok && !out.empty()) std::memcpy(out.data(), compressed.data(), out.size());
	}else if(entry.method == 8){
		std::int32_t written = InflateRaw(compressed.data(), (std::uint32_t)compressed.size(), out.data(), (std::uint32_t)out.size());
		ok = written >= 0 && (std::uint64_t)written == entry.uncompressedSize;
	}
	if(!ok){ out.clear(); return Fail(error, "decompression failed for " + entry.name); }
	if(Crc32(out.data(), out.size()) != entry.crc32){ out.clear(); return Fail(error, "CRC mismatch for " + entry.name); }
	return true;
}

static int CompareClientPath(const std::string &a, const std::string &b)
{
	std::string na = BpcArchive::NormalizePath(a), nb = BpcArchive::NormalizePath(b);
	if(na < nb) return -1;
	if(na > nb) return 1;
	return 0;
}

void BpcArchive::SortCatalogueLikeClient()
{
	entries_.erase(std::remove_if(entries_.begin(), entries_.end(), [](const ArchiveEntry &e){ return e.directory; }), entries_.end());
	std::stable_sort(entries_.begin(), entries_.end(), [](const ArchiveEntry &a, const ArchiveEntry &b){
		return CompareClientPath(a.name, b.name) < 0;
	});
}

} // namespace brassets

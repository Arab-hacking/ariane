#ifndef REVC_CUSTOM_BPCPIPELINE_H
#define REVC_CUSTOM_BPCPIPELINE_H

// Standalone Android custom/zip (.bpc) manifest, virtual archive addressing,
// zero-copy .btx (btxFlags + KTX 1.1) GPU descriptor parser, and FreezeMonitor.
// Kept free of RenderWare and OpenGL header dependencies so it compiles cleanly
// in both the engine and standalone C++ unit tests.

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <set>
#include <string>
#include <vector>

namespace bpcpipeline {

// 32-bit flat archive descriptor matching STARTUP_PIPELINE.md section 3.3:
//   high 8 bits  (addr >> 24)      : archive index (0..254; 0xFF reserved for INVALID)
//   low  24 bits (addr & 0xFFFFFF) : entry index inside that archive (0..16,777,215)
static const uint32_t BPC_ADDR_INVALID = 0xFFFFFFFFu;
static const uint8_t  BPC_MAX_ARCHIVES = 254u;

inline uint32_t MakeBpcAddr(uint8_t archiveId, uint32_t entryIdx)
{
	if(archiveId > BPC_MAX_ARCHIVES || entryIdx > 0x00FFFFFFu)
		return BPC_ADDR_INVALID;
	return ((uint32_t)archiveId << 24) | (entryIdx & 0x00FFFFFFu);
}

inline bool IsValidBpcAddr(uint32_t addr)
{
	return addr != BPC_ADDR_INVALID && (uint8_t)(addr >> 24) <= BPC_MAX_ARCHIVES;
}

inline uint8_t BpcAddrArchive(uint32_t addr)
{
	return (uint8_t)(addr >> 24);
}

inline uint32_t BpcAddrEntry(uint32_t addr)
{
	return addr & 0x00FFFFFFu;
}

inline std::string ToLowerAscii(const std::string &s)
{
	std::string out(s);
	for(size_t i = 0; i < out.size(); i++){
		unsigned char c = (unsigned char)out[i];
		if(c >= 'A' && c <= 'Z')
			out[i] = (char)(c - 'A' + 'a');
	}
	return out;
}

inline bool EndsWithCI(const std::string &s, const char *suffix)
{
	size_t slen = std::strlen(suffix);
	if(s.size() < slen)
		return false;
	for(size_t i = 0; i < slen; i++){
		unsigned char a = (unsigned char)s[s.size() - slen + i];
		unsigned char b = (unsigned char)suffix[i];
		if(a >= 'A' && a <= 'Z') a = (unsigned char)(a - 'A' + 'a');
		if(b >= 'A' && b <= 'Z') b = (unsigned char)(b - 'A' + 'a');
		if(a != b)
			return false;
	}
	return true;
}

inline bool StartsWithCI(const std::string &s, const char *prefix)
{
	size_t plen = std::strlen(prefix);
	if(s.size() < plen)
		return false;
	for(size_t i = 0; i < plen; i++){
		unsigned char a = (unsigned char)s[i];
		unsigned char b = (unsigned char)prefix[i];
		if(a >= 'A' && a <= 'Z') a = (unsigned char)(a - 'A' + 'a');
		if(b >= 'A' && b <= 'Z') b = (unsigned char)(b - 'A' + 'a');
		if(a != b)
			return false;
	}
	return true;
}

// Normalizes a manifest path ("mesh\\world_0.bpc" -> "mesh/world_0.bpc") and
// rejects empty paths, drive letters, and ".." traversal segments.
inline std::string SanitizeManifestRelPath(const std::string &raw)
{
	std::string out;
	size_t b = 0, e = raw.size();
	while(b < e && (raw[b] == ' ' || raw[b] == '\t' || raw[b] == '\r' || raw[b] == '\n' || raw[b] == '"'))
		b++;
	while(e > b && (raw[e - 1] == ' ' || raw[e - 1] == '\t' || raw[e - 1] == '\r' || raw[e - 1] == '\n' || raw[e - 1] == '"'))
		e--;
	for(size_t i = b; i < e; i++){
		char c = raw[i];
		if(c == '\\') c = '/';
		if(c == ':')
			return std::string();
		if(c == '/' && (out.empty() || out[out.size() - 1] == '/'))
			continue;
		out.push_back(c);
	}
	while(out.size() >= 2 && out[0] == '.' && out[1] == '/')
		out.erase(0, 2);
	while(!out.empty() && out[out.size() - 1] == '/')
		out.erase(out.size() - 1);
	if(out.empty())
		return std::string();

	size_t seg = 0;
	while(seg <= out.size()){
		size_t slash = out.find('/', seg);
		size_t len = (slash == std::string::npos) ? (out.size() - seg) : (slash - seg);
		if(len == 0 || (len == 1 && out[seg] == '.') || (len == 2 && out[seg] == '.' && out[seg + 1] == '.'))
			return std::string();
		if(slash == std::string::npos)
			break;
		seg = slash + 1;
	}
	return out;
}

inline void StripLineComment(std::string &line)
{
	for(size_t i = 0; i < line.size(); i++){
		if(line[i] == '#' || line[i] == ';'){
			line.erase(i);
			return;
		}
		if(line[i] == '/' && i + 1 < line.size() && line[i + 1] == '/'){
			line.erase(i);
			return;
		}
	}
}

inline std::string ExtractFirstKeyword(const std::string &rawLine)
{
	std::string line(rawLine);
	while(line.size() >= 3 && (unsigned char)line[0] == 0xEF &&
	      (unsigned char)line[1] == 0xBB && (unsigned char)line[2] == 0xBF)
		line.erase(0, 3);
	StripLineComment(line);
	size_t p = 0;
	while(p < line.size() && (line[p] == ' ' || line[p] == '\t' || line[p] == '\r'))
		p++;
	size_t kwStart = p;
	while(p < line.size() && line[p] != ' ' && line[p] != '\t' && line[p] != '\r')
		p++;
	if(p == kwStart)
		return std::string();
	return ToLowerAscii(line.substr(kwStart, p - kwStart));
}

inline bool ExtractDirectiveArg(const std::string &rawLine, const char *directive, std::string &outArg)
{
	std::string line(rawLine);
	while(line.size() >= 3 && (unsigned char)line[0] == 0xEF &&
	      (unsigned char)line[1] == 0xBB && (unsigned char)line[2] == 0xBF)
		line.erase(0, 3);
	StripLineComment(line);
	size_t p = 0;
	while(p < line.size() && (line[p] == ' ' || line[p] == '\t' || line[p] == '\r'))
		p++;
	size_t kwStart = p;
	while(p < line.size() && line[p] != ' ' && line[p] != '\t' && line[p] != '\r')
		p++;
	if(p == kwStart)
		return false;
	std::string kw = ToLowerAscii(line.substr(kwStart, p - kwStart));
	std::string want = ToLowerAscii(std::string(directive));
	if(kw != want)
		return false;
	while(p < line.size() && (line[p] == ' ' || line[p] == '\t'))
		p++;
	if(p >= line.size())
		return false;
	outArg = SanitizeManifestRelPath(line.substr(p));
	return !outArg.empty();
}

// Parses "CDIMAGE mesh\<archive>.bpc" entries from data/config.dat in order.
inline std::vector<std::string> ParseConfigCdImages(const char *data, size_t size)
{
	std::vector<std::string> out;
	std::set<std::string> seen;
	if(!data || size == 0)
		return out;

	size_t pos = 0;
	while(pos < size){
		size_t nl = pos;
		while(nl < size && data[nl] != '\n')
			nl++;
		std::string line(data + pos, nl - pos);
		pos = nl + 1;

		if(ExtractFirstKeyword(line) == "exit")
			break;
		std::string rel;
		if(!ExtractDirectiveArg(line, "CDIMAGE", rel))
			continue;
		if(!EndsWithCI(rel, ".bpc"))
			continue;
		std::string key = ToLowerAscii(rel);
		if(seen.insert(key).second)
			out.push_back(rel);
	}
	return out;
}

inline std::string PathFileName(const std::string &p)
{
	size_t s = p.find_last_of("/\\");
	return (s == std::string::npos) ? p : p.substr(s + 1);
}

inline std::string PathStripAllExt(const std::string &p)
{
	std::string out = p;
	for(size_t i = 0; i < out.size(); i++)
		if(out[i] == '\\') out[i] = '/';
	size_t s = out.rfind('/');
	size_t d = out.find('.', (s == std::string::npos) ? 0 : (s + 1));
	return (d == std::string::npos) ? out : out.substr(0, d);
}

inline std::string PathStemLastExt(const std::string &p)
{
	std::string f = PathFileName(p);
	size_t d = f.rfind('.');
	return (d == std::string::npos) ? f : f.substr(0, d);
}

// Parses "TEXDB <base>" entries from data/texdb.dat in declaration order.
// Strips any trailing .astc.bpc / .dxt.bpc / .pvrtc.bpc / .etc2.bpc / .bpc / .zip / .tmb suffix
// so callers uniformly expand <base> -> <base>.<fmt>.{bpc,zip}[.tmb].
inline std::vector<std::string> ParseTexDbManifest(const char *data, size_t size)
{
	static const char *const kSuffixes[] = {
		".astc.bpc.tmb", ".etc2.bpc.tmb", ".pvrtc.bpc.tmb", ".dxt.bpc.tmb",
		".astc.zip.tmb", ".etc2.zip.tmb", ".pvrtc.zip.tmb", ".dxt.zip.tmb",
		".astc.bpc", ".etc2.bpc", ".pvrtc.bpc", ".dxt.bpc",
		".astc.zip", ".etc2.zip", ".pvrtc.zip", ".dxt.zip",
		".astc.tmb", ".etc2.tmb", ".pvrtc.tmb", ".dxt.tmb",
		".bpc.tmb", ".zip.tmb",
		".bpc", ".zip", ".tmb"
	};
	std::vector<std::string> out;
	std::set<std::string> seen;
	if(!data || size == 0)
		return out;

	size_t pos = 0;
	while(pos < size){
		size_t nl = pos;
		while(nl < size && data[nl] != '\n')
			nl++;
		std::string line(data + pos, nl - pos);
		pos = nl + 1;

		std::string rel;
		if(!ExtractDirectiveArg(line, "TEXDB", rel))
			continue;
		for(size_t s = 0; s < sizeof(kSuffixes) / sizeof(kSuffixes[0]); s++){
			if(EndsWithCI(rel, kSuffixes[s])){
				rel.erase(rel.size() - std::strlen(kSuffixes[s]));
				break;
			}
		}
		if(rel.empty())
			continue;
		std::string key = ToLowerAscii(rel);
		if(seen.insert(key).second)
			out.push_back(rel);
	}
	return out;
}

inline void AppendUniquePath(std::vector<std::string> &list, const std::string &path)
{
	std::string key = ToLowerAscii(path);
	for(size_t i = 0; i < list.size(); i++)
		if(ToLowerAscii(list[i]) == key)
			return;
	list.push_back(path);
}

// Candidate filesystem paths for a CDIMAGE entry under <customRoot> (e.g. "custom").
// Primary layout per STARTUP_PIPELINE.md: <customRoot>/zip/mesh/<archive>.bpc.
inline std::vector<std::string> BuildCdImageCandidates(const std::string &customRoot, const std::string &relPath)
{
	std::vector<std::string> cands;
	std::string clean = SanitizeManifestRelPath(relPath);
	if(clean.empty())
		return cands;
	std::string root = customRoot;
	while(!root.empty() && (root[root.size() - 1] == '/' || root[root.size() - 1] == '\\'))
		root.erase(root.size() - 1);

	if(StartsWithCI(clean, "zip/")){
		AppendUniquePath(cands, root + "/" + clean);
	}else{
		AppendUniquePath(cands, root + "/zip/" + clean);
		if(!StartsWithCI(clean, "mesh/"))
			AppendUniquePath(cands, root + "/zip/mesh/" + clean);
		AppendUniquePath(cands, root + "/" + clean);
	}
	return cands;
}

// Candidate filesystem paths for a TEXDB entry's main .astc.bpc archive.
// Handles both "textures/Characters" and bare "text" entries from texdb.dat.
inline std::vector<std::string> BuildTexDbBpcCandidates(const std::string &customRoot, const std::string &basePath)
{
	std::vector<std::string> cands;
	std::string clean = SanitizeManifestRelPath(basePath);
	if(clean.empty())
		return cands;
	std::string root = customRoot;
	while(!root.empty() && (root[root.size() - 1] == '/' || root[root.size() - 1] == '\\'))
		root.erase(root.size() - 1);

	const bool hasDir = (clean.find('/') != std::string::npos);
	if(StartsWithCI(clean, "zip/")){
		AppendUniquePath(cands, root + "/" + clean + ".astc.bpc");
		AppendUniquePath(cands, root + "/" + clean + ".bpc");
		AppendUniquePath(cands, root + "/" + clean + ".etc2.bpc");
	}else{
		if(!hasDir){
			AppendUniquePath(cands, root + "/zip/textures/" + clean + ".astc.bpc");
			AppendUniquePath(cands, root + "/zip/" + clean + ".astc.bpc");
			AppendUniquePath(cands, root + "/zip/textures/" + clean + ".bpc");
			AppendUniquePath(cands, root + "/zip/" + clean + ".bpc");
			AppendUniquePath(cands, root + "/zip/textures/" + clean + ".etc2.bpc");
			AppendUniquePath(cands, root + "/zip/" + clean + ".etc2.bpc");
			AppendUniquePath(cands, root + "/textures/" + clean + ".astc.bpc");
			AppendUniquePath(cands, root + "/" + clean + ".astc.bpc");
			AppendUniquePath(cands, root + "/textures/" + clean + ".bpc");
			AppendUniquePath(cands, root + "/" + clean + ".bpc");
			AppendUniquePath(cands, root + "/textures/" + clean + ".etc2.bpc");
			AppendUniquePath(cands, root + "/" + clean + ".etc2.bpc");
		}else{
			AppendUniquePath(cands, root + "/zip/" + clean + ".astc.bpc");
			AppendUniquePath(cands, root + "/zip/" + clean + ".bpc");
			AppendUniquePath(cands, root + "/zip/" + clean + ".etc2.bpc");
			// the pack layout in the game root itself: ./textures/<db>.astc.bpc
			AppendUniquePath(cands, root + "/" + clean + ".astc.bpc");
			AppendUniquePath(cands, root + "/" + clean + ".bpc");
			AppendUniquePath(cands, root + "/" + clean + ".etc2.bpc");
		}
	}
	return cands;
}

// Candidate filesystem paths for a TEXDB entry's companion .tmb thumbnail archive.
// Real-world BR mobile packages name the companion "<db>.<fmt>.bpc.tmb" (e.g.
// "textures/br_tex_mobile.astc.bpc.tmb" per MODEL_TEXTURE_STREAMING.md §2.1);
// also support ".bpc.tmb", ".tmb", and ".astc.tmb" fallbacks.
inline std::vector<std::string> BuildTexDbTmbCandidates(const std::string &customRoot, const std::string &basePath)
{
	std::vector<std::string> cands;
	std::string clean = SanitizeManifestRelPath(basePath);
	if(clean.empty())
		return cands;
	std::string root = customRoot;
	while(!root.empty() && (root[root.size() - 1] == '/' || root[root.size() - 1] == '\\'))
		root.erase(root.size() - 1);

	const bool hasDir = (clean.find('/') != std::string::npos);
	if(StartsWithCI(clean, "zip/")){
		AppendUniquePath(cands, root + "/" + clean + ".astc.bpc.tmb");
		AppendUniquePath(cands, root + "/" + clean + ".bpc.tmb");
		AppendUniquePath(cands, root + "/" + clean + ".tmb");
		AppendUniquePath(cands, root + "/" + clean + ".astc.tmb");
		AppendUniquePath(cands, root + "/" + clean + ".etc2.bpc.tmb");
		AppendUniquePath(cands, root + "/" + clean + ".etc2.tmb");
	}else if(!hasDir){
		AppendUniquePath(cands, root + "/zip/textures/" + clean + ".astc.bpc.tmb");
		AppendUniquePath(cands, root + "/zip/" + clean + ".astc.bpc.tmb");
		AppendUniquePath(cands, root + "/zip/textures/" + clean + ".bpc.tmb");
		AppendUniquePath(cands, root + "/zip/" + clean + ".bpc.tmb");
		AppendUniquePath(cands, root + "/zip/textures/" + clean + ".tmb");
		AppendUniquePath(cands, root + "/zip/" + clean + ".tmb");
		AppendUniquePath(cands, root + "/zip/textures/" + clean + ".astc.tmb");
		AppendUniquePath(cands, root + "/zip/" + clean + ".astc.tmb");
		AppendUniquePath(cands, root + "/zip/textures/" + clean + ".etc2.bpc.tmb");
		AppendUniquePath(cands, root + "/zip/" + clean + ".etc2.bpc.tmb");
		AppendUniquePath(cands, root + "/zip/textures/" + clean + ".etc2.tmb");
		AppendUniquePath(cands, root + "/zip/" + clean + ".etc2.tmb");
		AppendUniquePath(cands, root + "/textures/" + clean + ".astc.bpc.tmb");
		AppendUniquePath(cands, root + "/" + clean + ".astc.bpc.tmb");
		AppendUniquePath(cands, root + "/textures/" + clean + ".bpc.tmb");
		AppendUniquePath(cands, root + "/" + clean + ".bpc.tmb");
		AppendUniquePath(cands, root + "/textures/" + clean + ".tmb");
		AppendUniquePath(cands, root + "/" + clean + ".tmb");
		AppendUniquePath(cands, root + "/textures/" + clean + ".astc.tmb");
		AppendUniquePath(cands, root + "/" + clean + ".astc.tmb");
		AppendUniquePath(cands, root + "/textures/" + clean + ".etc2.bpc.tmb");
		AppendUniquePath(cands, root + "/" + clean + ".etc2.bpc.tmb");
		AppendUniquePath(cands, root + "/textures/" + clean + ".etc2.tmb");
		AppendUniquePath(cands, root + "/" + clean + ".etc2.tmb");
	}else{
		AppendUniquePath(cands, root + "/zip/" + clean + ".astc.bpc.tmb");
		AppendUniquePath(cands, root + "/zip/" + clean + ".bpc.tmb");
		AppendUniquePath(cands, root + "/zip/" + clean + ".tmb");
		AppendUniquePath(cands, root + "/zip/" + clean + ".astc.tmb");
		AppendUniquePath(cands, root + "/zip/" + clean + ".etc2.bpc.tmb");
		AppendUniquePath(cands, root + "/zip/" + clean + ".etc2.tmb");
		// the pack layout in the game root itself: ./textures/<db>.astc.bpc.tmb
		AppendUniquePath(cands, root + "/" + clean + ".astc.bpc.tmb");
		AppendUniquePath(cands, root + "/" + clean + ".bpc.tmb");
		AppendUniquePath(cands, root + "/" + clean + ".tmb");
		AppendUniquePath(cands, root + "/" + clean + ".astc.tmb");
		AppendUniquePath(cands, root + "/" + clean + ".etc2.bpc.tmb");
		AppendUniquePath(cands, root + "/" + clean + ".etc2.tmb");
	}
	return cands;
}

struct TexDbFormatCaps {
	bool astcSupported;
	bool dxtSupported;
	bool pvrtcSupported;
	bool etc2Supported;

	TexDbFormatCaps()
		: astcSupported(false), dxtSupported(false), pvrtcSupported(false), etc2Supported(false) {}
	TexDbFormatCaps(bool astc, bool dxt, bool pvrtc, bool etc2)
		: astcSupported(astc), dxtSupported(dxt), pvrtcSupported(pvrtc), etc2Supported(etc2) {}
};

struct TexDbArchivePair {
	std::string fullPath;
	std::vector<std::string> tmbCandidates;
};

// Format suffix order matching client priority: ASTC > DXT > PVRTC > ETC2.
// GPU-supported formats come first, then bare (""), then CPU-fallback formats
// (with ASTC / ETC2 ahead of DXT / PVRTC since brtex CPU-decodes ASTC & ETC2).
inline std::vector<std::string> BuildTexDbFormatSuffixOrder(const TexDbFormatCaps &caps)
{
	std::vector<std::string> order;
	auto addUnique = [&](const char *s) {
		std::string str(s);
		for(size_t i = 0; i < order.size(); i++)
			if(order[i] == str)
				return;
		order.push_back(str);
	};
	if(caps.astcSupported)  addUnique(".astc");
	if(caps.dxtSupported)   addUnique(".dxt");
	if(caps.pvrtcSupported) addUnique(".pvrtc");
	if(caps.etc2Supported)  addUnique(".etc2");
	addUnique("");
	addUnique(".astc");
	addUnique(".etc2");
	addUnique(".dxt");
	addUnique(".pvrtc");
	return order;
}

// Paired (full archive, matching companion .tmb candidates) search list for a TEXDB entry.
// Each pair keeps the container extension (.bpc, .zip) and format (.astc/.dxt/.pvrtc/.etc2)
// synchronized between full and thumbnail archives.
inline std::vector<TexDbArchivePair> BuildTexDbArchivePairCandidates(
	const std::string &customRoot, const std::string &basePath, const TexDbFormatCaps &caps)
{
	std::vector<TexDbArchivePair> out;
	std::string clean = SanitizeManifestRelPath(basePath);
	if(clean.empty())
		return out;
	std::string root = customRoot;
	while(!root.empty() && (root[root.size() - 1] == '/' || root[root.size() - 1] == '\\'))
		root.erase(root.size() - 1);

	std::vector<std::string> stems;
	const bool hasDir = (clean.find('/') != std::string::npos);
	if(StartsWithCI(clean, "zip/")){
		AppendUniquePath(stems, root + "/" + clean);
	}else if(!hasDir){
		AppendUniquePath(stems, root + "/zip/textures/" + clean);
		AppendUniquePath(stems, root + "/zip/" + clean);
		AppendUniquePath(stems, root + "/textures/" + clean);
		AppendUniquePath(stems, root + "/" + clean);
	}else{
		AppendUniquePath(stems, root + "/zip/" + clean);
		AppendUniquePath(stems, root + "/" + clean);
	}

	const std::vector<std::string> fmts = BuildTexDbFormatSuffixOrder(caps);
	static const char *const kContainers[2] = { ".bpc", ".zip" };
	std::set<std::string> seenFull;
	for(size_t fi = 0; fi < fmts.size(); fi++){
		const std::string &fmt = fmts[fi];
		for(int ci = 0; ci < 2; ci++){
			const char *ext = kContainers[ci];
			for(size_t si = 0; si < stems.size(); si++){
				const std::string &stem = stems[si];
				std::string full = stem + fmt + ext;
				std::string key = ToLowerAscii(full);
				if(!seenFull.insert(key).second)
					continue;
				TexDbArchivePair pair;
				pair.fullPath = full;
				AppendUniquePath(pair.tmbCandidates, full + ".tmb");
				if(!fmt.empty())
					AppendUniquePath(pair.tmbCandidates, stem + fmt + ".tmb");
				AppendUniquePath(pair.tmbCandidates, stem + std::string(ext) + ".tmb");
				AppendUniquePath(pair.tmbCandidates, stem + ".tmb");
				out.push_back(pair);
			}
		}
	}
	return out;
}

// ---------------------------------------------------------------------------
// .btx parser with original-client (TextureDatabase + TinyKtx) semantics.
// A .btx file is a u32 btxFlags followed by a KTX 1.1 container. The client
// never CPU-decodes compressed data: every stored mip level is uploaded to
// GL verbatim (glCompressedTexImage2D) with the header's glInternalFormat,
// alpha handling is decided ONLY by btxFlags bit 0x02 (compressed blocks are
// never inspected), and the compressed/uncompressed split is also driven by
// btxFlags: (flags & 0x0C) == 0 -> compressed path, anything else -> the
// uncompressed glType-based raster formats. No .txd is ever built.
// ---------------------------------------------------------------------------

enum BtxGlConstants : uint32_t {
	BTX_GL_RGB                               = 0x1907u,
	BTX_GL_RGBA                              = 0x1908u,
	BTX_GL_UNSIGNED_BYTE                     = 0x1401u,
	BTX_GL_UNSIGNED_SHORT_4_4_4_4            = 0x8033u,
	BTX_GL_UNSIGNED_SHORT_5_5_5_1            = 0x8034u,
	BTX_GL_UNSIGNED_SHORT_5_6_5              = 0x8363u,
	BTX_GL_UNSIGNED_SHORT_5_6_5_REV          = 0x8364u,
	BTX_GL_RGB8                              = 0x8051u,
	BTX_GL_RGBA4                             = 0x8056u,
	BTX_GL_RGB5_A1                           = 0x8057u,
	BTX_GL_RGBA8                             = 0x8058u,
	BTX_GL_RGB565                            = 0x8D62u,
	BTX_GL_COMPRESSED_RGB_S3TC_DXT1          = 0x83F0u,
	BTX_GL_COMPRESSED_RGBA_S3TC_DXT5         = 0x83F3u,
	BTX_GL_COMPRESSED_RGBA_PVRTC_4BPPV1      = 0x8C00u,
	BTX_GL_COMPRESSED_RGBA_PVRTC_2BPPV1      = 0x8C03u,
	BTX_GL_COMPRESSED_R11_EAC                = 0x9270u,
	BTX_GL_COMPRESSED_SIGNED_RG11_EAC        = 0x9273u,
	BTX_GL_COMPRESSED_RGB8_ETC2              = 0x9274u,
	BTX_GL_COMPRESSED_SRGB8_ETC2             = 0x9275u,
	BTX_GL_COMPRESSED_RGBA8_ETC2_EAC         = 0x9278u,
	BTX_GL_COMPRESSED_SRGB8_ALPHA8_ETC2_EAC  = 0x9279u,
	BTX_GL_ETC1_RGB8_OES                     = 0x8D64u,
	BTX_GL_COMPRESSED_RGBA_ASTC_4x4_KHR      = 0x93B0u,
	BTX_GL_COMPRESSED_RGBA_ASTC_12x12_KHR    = 0x93BDu,
	BTX_GL_COMPRESSED_SRGB8_ALPHA8_ASTC_4x4  = 0x93D0u,
	BTX_GL_COMPRESSED_SRGB8_ALPHA8_ASTC_12x12= 0x93DDu
};

// Compressed-format families by glInternalFormat (the client picks the
// archive family by GL capability and then trusts the header verbatim).
inline bool BtxIsAstcInternalFormat(uint32_t f)
{
	return (f >= BTX_GL_COMPRESSED_RGBA_ASTC_4x4_KHR && f <= BTX_GL_COMPRESSED_RGBA_ASTC_12x12_KHR) ||
	       (f >= BTX_GL_COMPRESSED_SRGB8_ALPHA8_ASTC_4x4 && f <= BTX_GL_COMPRESSED_SRGB8_ALPHA8_ASTC_12x12);
}
inline bool BtxIsEtc2InternalFormat(uint32_t f)
{
	return (f >= BTX_GL_COMPRESSED_R11_EAC && f <= BTX_GL_COMPRESSED_SRGB8_ALPHA8_ETC2_EAC) ||
	       f == BTX_GL_ETC1_RGB8_OES;
}
inline bool BtxIsS3tcInternalFormat(uint32_t f)
{
	return f >= BTX_GL_COMPRESSED_RGB_S3TC_DXT1 && f <= BTX_GL_COMPRESSED_RGBA_S3TC_DXT5;
}
inline bool BtxIsPvrtcInternalFormat(uint32_t f)
{
	return (f >= BTX_GL_COMPRESSED_RGBA_PVRTC_4BPPV1 && f <= BTX_GL_COMPRESSED_RGBA_PVRTC_2BPPV1) ||
	       (f >= 0x8D00u && f <= 0x8D03u);
}

struct BtxMipSlice {
	uint32_t width;
	uint32_t height;
	uint32_t dataOffset;       // byte offset from start of the .btx buffer
	uint32_t byteSize;         // payload size for glCompressedTexImage2D / glTexImage2D
	uint8_t  unpackAlignment;  // 1 or 4 for glPixelStorei(GL_UNPACK_ALIGNMENT, ...)
};

struct BtxKtxGpuInfo {
	uint32_t btxFlags;         // .btx prefix: 0x02 alpha, 0x0C uncompressed, 0x10 -> Texture bit2
	uint32_t width;            // post-mip-policy dimensions of the first uploaded level
	uint32_t height;
	uint32_t glInternalFormat; // header value (sRGB ASTC mapped to its linear twin, headerWasSrgb)
	uint32_t glFormat;         // GL_RGBA / GL_RGB for uncompressed; header value for compressed
	uint32_t glType;           // 0 for compressed, GL_UNSIGNED_* for uncompressed
	uint8_t  bpp;              // bytes per pixel for uncompressed (2, 3, or 4); 0 for compressed
	uint8_t  blockW;           // compressed block footprint (metadata only); 1 for uncompressed
	uint8_t  blockH;
	bool     isCompressed;     // (btxFlags & 0x0C) == 0, exactly like the client
	bool     isAstc;
	bool     headerWasSrgb;
	bool     hasAlpha;         // btxFlags & 0x02 only; pixel data is never probed
	bool     hasMips;          // post-policy level count != 1
	std::vector<BtxMipSlice> mips;
};

inline uint32_t ReadLE32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

// Parses a .btx buffer (u32 btxFlags + KTX 1.1 container) into direct GL
// upload slices, following the original client's TinyKtx reader:
//  - header checks: KTX identifier, endianness == 0x04030201 (byte-swapped
//    files are rejected, exactly like TinyKtx_ReadHeader), faces 1 or 6;
//  - numberOfMipmapLevels == 0 means 1; every level is stored as
//    u32 imageSize + data, each level record padded to 4 bytes;
//  - mip policy shared by CreateRaster/UpdateRaster: loadTopMip == false
//    drops the top level (dimensions halved) when more than one level
//    remains, keepMips == false collapses the texture to a single level,
//    and the first uploaded level is skip = (levels != 1) ? !loadTopMip : 0.
// Cubemap files (faces == 6) are rejected: reVC binds 2D textures only.
// Bounds checks stand in for the client's stream reads and only reject
// files the client would fail to read as well.
inline bool ParseBtxKtxGpu(const uint8_t *data, size_t size, BtxKtxGpuInfo &out,
                           std::string *err = nullptr,
                           bool loadTopMip = true, bool keepMips = true)
{
	static const uint8_t kKtx11Magic[12] = {
		0xAB, 0x4B, 0x54, 0x58, 0x20, 0x31, 0x31, 0xBB, 0x0D, 0x0A, 0x1A, 0x0A
	};
	static const uint8_t kAstcBlocks[14][2] = {
		{ 4, 4 }, { 5, 4 }, { 5, 5 }, { 6, 5 }, { 6, 6 }, { 8, 5 }, { 8, 6 },
		{ 8, 8 }, { 10, 5 }, { 10, 6 }, { 10, 8 }, { 10, 10 }, { 12, 10 }, { 12, 12 }
	};

	out = BtxKtxGpuInfo();
	if(!data || size < 68 || std::memcmp(data + 4, kKtx11Magic, 12) != 0){
		if(err) *err = "not a BTX/KTX11 container";
		return false;
	}

	out.btxFlags = ReadLE32(data);
	const uint8_t *k = data + 4;
	const size_t kn = size - 4;
	if(ReadLE32(k + 12) != 0x04030201u){
		if(err) *err = "unsupported big-endian KTX11";
		return false;
	}

	const uint32_t glType         = ReadLE32(k + 16);
	const uint32_t glFormat       = ReadLE32(k + 24);
	const uint32_t glInternalOrig = ReadLE32(k + 28);
	const uint32_t fileW          = ReadLE32(k + 36);
	const uint32_t fileH          = ReadLE32(k + 40);
	const uint32_t faces          = ReadLE32(k + 52);
	uint32_t fileMips             = ReadLE32(k + 56);
	const uint32_t kvBytes        = ReadLE32(k + 60);

	if(faces != 1 && faces != 6){
		if(err) *err = "KTX11 numberOfFaces must be 1 or 6";
		return false;
	}
	if(faces == 6){
		if(err) *err = "cubemap .btx not supported";
		return false;
	}
	if(fileW == 0 || fileH == 0 || fileW > 8192u || fileH > 8192u || 64ull + kvBytes > kn){
		if(err) *err = "invalid KTX11 dimensions or key-value size";
		return false;
	}
	if(fileMips == 0)
		fileMips = 1;
	if(fileMips > 16)
		fileMips = 16;

	// Mip policy, identical in the client's CreateRaster and UpdateRaster.
	uint32_t mips = fileMips;
	uint32_t w = fileW, h = fileH;
	if(!loadTopMip && mips > 1){
		mips -= 1;
		w >>= (w > 1) ? 1 : 0;
		h >>= (h > 1) ? 1 : 0;
	}
	if(!keepMips)
		mips = 1;
	const uint32_t skip = (mips != 1 && !loadTopMip) ? 1u : 0u;

	out.width = w;
	out.height = h;
	out.hasMips = (mips != 1);
	// The client takes alpha exclusively from btxFlags bit 0x02 and uploads
	// compressed blocks without ever looking inside them.
	out.hasAlpha = (out.btxFlags & 0x02u) != 0;
	out.isCompressed = (out.btxFlags & 0x0Cu) == 0;

	size_t off = 64u + (size_t)kvBytes;

	if(out.isCompressed){
		// Trust glInternalFormat verbatim (the client does not second-guess
		// the block footprint from level sizes). One deliberate deviation:
		// sRGB ASTC formats are mapped to their linear twins because the
		// reVC pipeline renders without an sRGB framebuffer, so the stored
		// texel values must be sampled unmodified.
		out.glInternalFormat = glInternalOrig;
		out.headerWasSrgb = (glInternalOrig >= BTX_GL_COMPRESSED_SRGB8_ALPHA8_ASTC_4x4 &&
		                     glInternalOrig <= BTX_GL_COMPRESSED_SRGB8_ALPHA8_ASTC_12x12);
		if(out.headerWasSrgb)
			out.glInternalFormat = BTX_GL_COMPRESSED_RGBA_ASTC_4x4_KHR +
			                       (glInternalOrig - BTX_GL_COMPRESSED_SRGB8_ALPHA8_ASTC_4x4);
		out.isAstc = BtxIsAstcInternalFormat(glInternalOrig);
		out.blockW = 4;
		out.blockH = 4;
		if(out.isAstc){
			uint32_t idx = out.headerWasSrgb
				? (glInternalOrig - BTX_GL_COMPRESSED_SRGB8_ALPHA8_ASTC_4x4)
				: (glInternalOrig - BTX_GL_COMPRESSED_RGBA_ASTC_4x4_KHR);
			out.blockW = kAstcBlocks[idx][0];
			out.blockH = kAstcBlocks[idx][1];
		}
		out.glFormat = glFormat;
		out.glType = glType;
		out.bpp = 0;

		uint32_t mw = fileW, mh = fileH;
		for(uint32_t m = 0; m < fileMips; m++){
			if(off + 4u > kn)
				break;
			uint32_t sz = ReadLE32(k + off);
			off += 4u;
			if(sz == 0 || off + sz > kn)
				break;
			if(m >= skip && m < skip + mips){
				BtxMipSlice slice;
				slice.width = mw;
				slice.height = mh;
				slice.dataOffset = (uint32_t)(4u + off);
				slice.byteSize = sz;   // stored imageSize, verbatim like TinyKtx_ImageSize
				slice.unpackAlignment = 1;
				out.mips.push_back(slice);
			}
			off += sz;
			off = (off + 3u) & ~(size_t)3u;
			mw = mw > 1u ? (mw / 2u) : 1u;
			mh = mh > 1u ? (mh / 2u) : 1u;
		}
		if(out.mips.empty()){
			if(err) *err = "no valid compressed KTX11 mip levels";
			return false;
		}
		return true;
	}

	// Uncompressed path: raster format selected by glType exactly like the
	// client's UpdateRaster (CreateRaster additionally accepts glType ==
	// GL_RGBA8, which is honoured here as well). GL_UNSIGNED_SHORT_5_5_5_1
	// is kept as a tolerated superset.
	if(glType == BTX_GL_UNSIGNED_BYTE || glType == BTX_GL_RGBA8){
		const bool isRgb = (glType == BTX_GL_UNSIGNED_BYTE && glFormat == BTX_GL_RGB);
		out.glInternalFormat = isRgb ? BTX_GL_RGB8 : BTX_GL_RGBA8;
		out.glFormat         = isRgb ? BTX_GL_RGB  : BTX_GL_RGBA;
		out.glType           = BTX_GL_UNSIGNED_BYTE;
		out.bpp              = isRgb ? 3 : 4;
	}else if(glType == BTX_GL_UNSIGNED_SHORT_4_4_4_4){
		out.glInternalFormat = BTX_GL_RGBA4;
		out.glFormat         = BTX_GL_RGBA;
		out.glType           = BTX_GL_UNSIGNED_SHORT_4_4_4_4;
		out.bpp              = 2;
	}else if(glType == BTX_GL_UNSIGNED_SHORT_5_6_5 || glType == BTX_GL_UNSIGNED_SHORT_5_6_5_REV){
		out.glInternalFormat = BTX_GL_RGB565;
		out.glFormat         = BTX_GL_RGB;
		out.glType           = glType; // preserve 0x8363 vs 0x8364 (REV)
		out.bpp              = 2;
	}else if(glType == BTX_GL_UNSIGNED_SHORT_5_5_5_1){
		out.glInternalFormat = BTX_GL_RGB5_A1;
		out.glFormat         = BTX_GL_RGBA;
		out.glType           = BTX_GL_UNSIGNED_SHORT_5_5_5_1;
		out.bpp              = 2;
	}else{
		if(err) *err = "unsupported uncompressed KTX11 glType";
		return false;
	}

	out.blockW = 1;
	out.blockH = 1;
	out.isAstc = false;
	out.headerWasSrgb = false;

	uint32_t mw = fileW, mh = fileH;
	for(uint32_t m = 0; m < fileMips; m++){
		if(off + 4u > kn)
			break;
		uint32_t sz = ReadLE32(k + off);
		off += 4u;
		if(sz == 0 || off + sz > kn)
			break;
		if(m >= skip && m < skip + mips){
			uint64_t rowBytes = (uint64_t)mw * out.bpp;
			uint64_t rowPitch4 = (rowBytes + 3ull) & ~3ull;
			uint8_t align = 4;
			uint64_t needed = rowPitch4 * mh;
			if((uint64_t)sz < needed){
				if((uint64_t)sz < rowBytes * mh)
					break;
				align = 1;
				needed = rowBytes * mh;
			}
			BtxMipSlice slice;
			slice.width = mw;
			slice.height = mh;
			slice.dataOffset = (uint32_t)(4u + off);
			slice.byteSize = (uint32_t)needed;
			slice.unpackAlignment = align;
			out.mips.push_back(slice);
		}
		off += sz;
		off = (off + 3u) & ~(size_t)3u;
		mw = mw > 1u ? (mw / 2u) : 1u;
		mh = mh > 1u ? (mh / 2u) : 1u;
	}
	if(out.mips.empty()){
		if(err) *err = "no valid uncompressed KTX11 mip levels";
		return false;
	}
	return true;
}

// ---------------------------------------------------------------------------
// FreezeMonitor & per-frame main-thread GPU substitution budget tracker
// (STARTUP_PIPELINE.md sections 3.6 & 5.8)

} // namespace bpcpipeline

#endif

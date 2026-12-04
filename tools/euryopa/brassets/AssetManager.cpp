#include "AssetManager.h"
#include "BpcPipeline.h"
#include "BrFormats.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <sys/stat.h>
#ifdef _WIN32
#include <direct.h>
#define BR_MKDIR(path) _mkdir(path)
#else
#include <unistd.h>
#define BR_MKDIR(path) mkdir(path, 0755)
#endif

namespace brassets {

static bool Exists(const std::string &path)
{
	FILE *f = std::fopen(path.c_str(), "rb");
	if(!f) return false;
	std::fclose(f);
	return true;
}

static std::string Join(const std::string &a, const std::string &b)
{
	if(a.empty()) return b;
	if(b.empty()) return a;
	return a + ((a.back() == '/' || a.back() == '\\') ? "" : "/") + b;
}

static bool MakeDirectories(const std::string &path)
{
	if(path.empty()) return false;
	for(std::size_t i = 1; i <= path.size(); ++i){
		if(i != path.size() && path[i] != '/' && path[i] != '\\') continue;
		std::string part = path.substr(0, i);
		while(part.size() > 1 && (part.back() == '/' || part.back() == '\\')) part.pop_back();
		if(part.empty() || part == "/" || (part.size() == 2 && part[1] == ':')) continue;
		if(BR_MKDIR(part.c_str()) != 0 && errno != EEXIST) return false;
	}
	return true;
}

static bool SafeRelativePath(const std::string &raw, std::string &out)
{
	out = BpcArchive::NormalizePath(raw);
	if(out.empty() || out[0] == '/' || out.find(':') != std::string::npos) return false;
	std::size_t start = 0;
	while(start <= out.size()){
		std::size_t end = out.find('/', start);
		std::string component = out.substr(start, end == std::string::npos ? out.size() - start : end - start);
		if(component.empty() || component == "." || component == "..") return false;
		if(end == std::string::npos) break;
		start = end + 1;
	}
	return true;
}

std::string AssetManager::AssetKey(const std::string &path)
{
	std::string file = bpcpipeline::PathFileName(path);
	std::string key = bpcpipeline::PathStripAllExt(file);
	return bpcpipeline::ToLowerAscii(key);
}

void AssetManager::Shutdown()
{
	textures_.clear();
	collisions_.clear();
	models_.clear();
	meshByPath_.clear();
	textureArchives_.clear();
	meshArchives_.clear();
	common_.reset();
	gameRoot_.clear();
	cacheRoot_.clear();
	diagnostics_ = Diagnostics();
}

bool AssetManager::OpenCommon(const std::string &root, std::string *error)
{
	const char *relative[] = { "common.bpc", "zip/common.bpc", "custom/zip/common.bpc" };
	std::string last;
	for(const char *candidate : relative){
		std::string path = Join(root, candidate);
		if(!Exists(path)) continue;
		std::unique_ptr<BpcArchive> archive(new BpcArchive());
		if(archive->Open(path, true, &last)){
			common_ = std::move(archive);
			return true;
		}
		diagnostics_.warnings.push_back(path + ": " + last);
	}
	if(error) *error = last.empty() ? "common.bpc was not found" : last;
	return false;
}

bool AssetManager::Initialise(const std::string &gameRoot, const std::string &cacheRoot, std::string *error)
{
	Shutdown();
	gameRoot_ = gameRoot.empty() ? "." : gameRoot;
	cacheRoot_ = cacheRoot;
	if(!OpenCommon(gameRoot_, error)) return false;
	diagnostics_.commonEntries = common_->Entries().size();

	std::vector<std::uint8_t> config, texdb;
	std::string readError;
	if(!ReadCommon("data/config.dat", config, &readError)){
		Shutdown();
		if(error) *error = "common.bpc has no readable data/config.dat: " + readError;
		return false;
	}
	MountMeshArchives(std::string((const char*)config.data(), config.size()));
	if(ReadCommon("data/texdb.dat", texdb, &readError))
		MountTextureArchives(std::string((const char*)texdb.data(), texdb.size()));
	else
		diagnostics_.warnings.push_back("data/texdb.dat: " + readError);

	if(!cacheRoot_.empty() && !ExtractCommon(&readError))
		diagnostics_.warnings.push_back("common extraction: " + readError);
	return true;
}

bool AssetManager::ReadLocation(const AssetLocation &where, std::vector<std::uint8_t> &out, std::string *error) const
{
	if(!where.archive) return false;
	return where.archive->Extract(where.entry, out, error);
}

bool AssetManager::ReadCommon(const std::string &path, std::vector<std::uint8_t> &out, std::string *error) const
{
	if(!common_){ out.clear(); if(error) *error = "common.bpc is not mounted"; return false; }
	return common_->Extract(path, out, error);
}

void AssetManager::IndexMesh(BpcArchive *archive)
{
	const std::vector<ArchiveEntry> &entries = archive->Entries();
	for(std::size_t i = 0; i < entries.size(); ++i){
		if(entries[i].directory) continue;
		std::string normalized = BpcArchive::NormalizePath(entries[i].name);
		AssetLocation where = { archive, i, archive->Path() + "::" + entries[i].name };
		meshByPath_.emplace(normalized, where);
		std::string lower = bpcpipeline::ToLowerAscii(normalized);
		if(bpcpipeline::EndsWithCI(lower, ".mod") || bpcpipeline::EndsWithCI(lower, ".dff")){
			models_.emplace(AssetKey(normalized), where);
			diagnostics_.models++;
		}else if(bpcpipeline::EndsWithCI(lower, ".cls") || bpcpipeline::EndsWithCI(lower, ".col")){
			collisions_.push_back(where);
			diagnostics_.collisions++;
		}else if(bpcpipeline::EndsWithCI(lower, ".ani") || bpcpipeline::EndsWithCI(lower, ".ifp")){
			diagnostics_.animations++;
		}
		diagnostics_.meshEntries++;
	}
}

void AssetManager::MountMeshArchives(const std::string &configText)
{
	std::vector<std::string> manifests = bpcpipeline::ParseConfigCdImages(configText.data(), configText.size());
	for(const std::string &manifest : manifests){
		std::vector<std::string> candidates = bpcpipeline::BuildCdImageCandidates(gameRoot_, manifest);
		std::string last;
		bool mounted = false;
		for(const std::string &path : candidates){
			if(!Exists(path)) continue;
			std::unique_ptr<BpcArchive> archive(new BpcArchive());
			if(!archive->Open(path, false, &last)) continue;
			archive->SortCatalogueLikeClient();
			IndexMesh(archive.get());
			meshArchives_.push_back(std::move(archive));
			diagnostics_.meshArchives++;
			mounted = true;
			break;
		}
		if(!mounted) diagnostics_.warnings.push_back("mesh archive not found: " + manifest + (last.empty() ? "" : " (" + last + ")"));
	}
}

void AssetManager::IndexTextures(BpcArchive *full, BpcArchive *thumbnail)
{
	const std::vector<ArchiveEntry> &catalogue = thumbnail ? thumbnail->Entries() : full->Entries();
	for(const ArchiveEntry &entry : catalogue){
		if(entry.directory) continue;
		std::string key = AssetKey(entry.name);
		if(key.empty() || textures_.find(key) != textures_.end()) continue;
		int fullIndex = full->Find(key + ".btx");
		if(fullIndex < 0) fullIndex = full->Find(entry.name);
		if(fullIndex < 0) continue;
		AssetLocation where = { full, (std::size_t)fullIndex, full->Path() + "::" + full->Entries()[(std::size_t)fullIndex].name };
		textures_.emplace(key, where);
		diagnostics_.textures++;
	}
}

void AssetManager::MountTextureArchives(const std::string &texdbText)
{
	std::vector<std::string> databases = bpcpipeline::ParseTexDbManifest(texdbText.data(), texdbText.size());
	bpcpipeline::TexDbFormatCaps caps(false, false, false, false);
	for(const std::string &database : databases){
		std::vector<bpcpipeline::TexDbArchivePair> pairs = bpcpipeline::BuildTexDbArchivePairCandidates(gameRoot_, database, caps);
		bool mounted = false;
		std::string last;
		for(const bpcpipeline::TexDbArchivePair &pair : pairs){
			if(!Exists(pair.fullPath)) continue;
			std::unique_ptr<BpcArchive> full(new BpcArchive());
			if(!full->Open(pair.fullPath, false, &last)) continue;
			full->SortCatalogueLikeClient();
			std::unique_ptr<BpcArchive> thumbnail;
			for(const std::string &tmbPath : pair.tmbCandidates){
				if(!Exists(tmbPath)) continue;
				thumbnail.reset(new BpcArchive());
				if(thumbnail->Open(tmbPath, false, &last)){
					thumbnail->SortCatalogueLikeClient();
					break;
				}
				thumbnail.reset();
			}
			IndexTextures(full.get(), thumbnail.get());
			textureArchives_.push_back(std::move(full));
			if(thumbnail) textureArchives_.push_back(std::move(thumbnail));
			diagnostics_.textureDatabases++;
			mounted = true;
			break;
		}
		if(!mounted) diagnostics_.warnings.push_back("texture database not found: " + database + (last.empty() ? "" : " (" + last + ")"));
	}
}

bool AssetManager::HasModel(const std::string &name) const
{
	return models_.find(AssetKey(name)) != models_.end();
}

bool AssetManager::ReadModel(const std::string &name, std::vector<std::uint8_t> &dff, std::string *error) const
{
	auto it = models_.find(AssetKey(name));
	if(it == models_.end()){ dff.clear(); if(error) *error = "model not found: " + name; return false; }
	if(!ReadLocation(it->second, dff, error)) return false;
	if(br::isMod(dff.data(), dff.size())){
		br::RwFixStats stats;
		std::string reason;
		if(!br::understandModInplace(dff, stats, reason, true)){
			dff.clear();
			if(error) *error = "invalid .mod " + name + ": " + reason;
			return false;
		}
	}else{
		br::RwFixStats stats;
		if(!br::normalizeDffToSA(dff, stats)){
			dff.clear();
			if(error) *error = "invalid RenderWare stream: " + name;
			return false;
		}
	}
	std::string validation = br::validateDff(dff, true);
	if(!validation.empty()){
		dff.clear();
		if(error) *error = "unsafe RenderWare model " + name + ": " + validation;
		return false;
	}
	return true;
}

bool AssetManager::ReadMeshEntry(const std::string &path, std::vector<std::uint8_t> &out, std::string *error) const
{
	auto it = meshByPath_.find(BpcArchive::NormalizePath(path));
	if(it == meshByPath_.end()){ out.clear(); if(error) *error = "mesh entry not found: " + path; return false; }
	return ReadLocation(it->second, out, error);
}

static bool ValidateCollisionFrames(const std::vector<std::uint8_t> &source)
{
	std::size_t pos = 0;
	int blocks = 0;
	while(pos < source.size()){
		if(source.size() - pos < 8) return false;
		std::uint32_t fourcc = br::rd32(source.data() + pos);
		std::uint32_t bodySize = br::rd32(source.data() + pos + 4);
		if(!br::isClsBlockFourcc(fourcc) || bodySize < 24u || bodySize > source.size() - pos - 8u)
			return false;
		std::size_t blockSize = 8u + bodySize;
		if((fourcc == br::FCC_COL2 || fourcc == br::FCC_COL3) && blockSize < 120u)
			return false;
		if(fourcc == br::FCC_COL2 || fourcc == br::FCC_COL3){
			const std::uint8_t *block = source.data() + pos;
			std::uint32_t spheres = block[72] | ((std::uint32_t)block[73] << 8);
			std::uint32_t boxes = block[74] | ((std::uint32_t)block[75] << 8);
			std::uint32_t faces = block[76] | ((std::uint32_t)block[77] << 8);
			std::uint32_t sphereOff = br::rd32(block + 84), boxOff = br::rd32(block + 88), faceOff = br::rd32(block + 100);
			auto rangeOk = [blockSize](std::uint32_t offset, std::uint32_t count, std::uint32_t stride){
				if(count == 0) return true;
				return offset >= 116u && offset <= blockSize - 4u &&
				       (std::uint64_t)offset + 4u + (std::uint64_t)count * stride <= blockSize;
			};
			if(!rangeOk(sphereOff, spheres, 20u) || !rangeOk(boxOff, boxes, 28u) || !rangeOk(faceOff, faces, 8u))
				return false;
		}
		pos += blockSize;
		++blocks;
	}
	return blocks != 0;
}

bool AssetManager::BuildCollisionArchive(std::vector<std::uint8_t> &col, std::string *error) const
{
	col.clear();
	for(const AssetLocation &where : collisions_){
		std::vector<std::uint8_t> source;
		std::string why;
		if(!ReadLocation(where, source, &why)){
			if(error) *error = why;
			return false;
		}
		if(!ValidateCollisionFrames(source)){
			if(error) *error = "invalid collision framing: " + where.source;
			return false;
		}
		br::ClsStats stats;
		std::vector<std::uint8_t> converted = br::convertClsToCol(source, stats);
		if(converted.empty() || stats.bad != 0 || stats.blocks == 0){
			if(error) *error = "invalid collision stream: " + where.source;
			return false;
		}
		col.insert(col.end(), converted.begin(), converted.end());
	}
	return true;
}

bool AssetManager::ReadTexture(const std::string &name, std::vector<std::uint8_t> &btx, std::string *error) const
{
	auto it = textures_.find(AssetKey(name));
	if(it == textures_.end()){ btx.clear(); if(error) *error = "texture not found: " + name; return false; }
	return ReadLocation(it->second, btx, error);
}

bool AssetManager::ExtractCommon(std::string *error)
{
	if(!common_ || cacheRoot_.empty()) return false;
	if(!MakeDirectories(cacheRoot_)) return error ? (*error = "cannot create cache root", false) : false;
	for(std::size_t i = 0; i < common_->Entries().size(); ++i){
		const ArchiveEntry &entry = common_->Entries()[i];
		if(entry.directory) continue;
		std::string relative;
		if(!SafeRelativePath(entry.name, relative)){
			if(error) *error = "unsafe path in common.bpc: " + entry.name;
			return false;
		}
		std::string target = Join(cacheRoot_, relative);
		std::size_t slash = target.find_last_of("/\\");
		if(slash != std::string::npos && !MakeDirectories(target.substr(0, slash))){
			if(error) *error = "cannot create directory for " + target;
			return false;
		}
		std::vector<std::uint8_t> bytes;
		std::string why;
		if(!common_->Extract(i, bytes, &why)){
			if(error) *error = why;
			return false;
		}
		FILE *f = std::fopen(target.c_str(), "wb");
		if(!f){ if(error) *error = "cannot write " + target; return false; }
		bool ok = bytes.empty() || std::fwrite(bytes.data(), 1, bytes.size(), f) == bytes.size();
		if(std::fclose(f) != 0) ok = false;
		if(!ok){ if(error) *error = "short write for " + target; return false; }
	}
	return true;
}

bool AssetManager::ResolveExtractedCommonPath(const std::string &path, std::string &physicalPath) const
{
	std::string relative;
	if(cacheRoot_.empty() || !SafeRelativePath(path, relative)) return false;
	physicalPath = Join(cacheRoot_, relative);
	return Exists(physicalPath);
}

} // namespace brassets

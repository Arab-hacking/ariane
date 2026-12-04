#pragma once

#include "BpcArchive.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace brassets {

struct AssetLocation {
	BpcArchive *archive = nullptr;
	std::size_t entry = 0;
	std::string source;
};

struct Diagnostics {
	std::size_t commonEntries = 0;
	std::size_t meshArchives = 0;
	std::size_t meshEntries = 0;
	std::size_t models = 0;
	std::size_t collisions = 0;
	std::size_t animations = 0;
	std::size_t textureDatabases = 0;
	std::size_t textures = 0;
	std::vector<std::string> warnings;
};

class AssetManager {
public:
	bool Initialise(const std::string &gameRoot, const std::string &cacheRoot, std::string *error = nullptr);
	void Shutdown();
	bool IsActive() const { return common_ != nullptr; }
	const Diagnostics &Stats() const { return diagnostics_; }

	bool ReadCommon(const std::string &path, std::vector<std::uint8_t> &out, std::string *error = nullptr) const;
	bool ResolveExtractedCommonPath(const std::string &path, std::string &physicalPath) const;
	bool ExtractCommon(std::string *error = nullptr);

	bool HasModel(const std::string &name) const;
	bool ReadModel(const std::string &name, std::vector<std::uint8_t> &dff, std::string *error = nullptr) const;
	bool ReadMeshEntry(const std::string &path, std::vector<std::uint8_t> &out, std::string *error = nullptr) const;
	bool BuildCollisionArchive(std::vector<std::uint8_t> &col, std::string *error = nullptr) const;
	bool ReadTexture(const std::string &name, std::vector<std::uint8_t> &btx, std::string *error = nullptr) const;

	static std::string AssetKey(const std::string &path);

private:
	bool OpenCommon(const std::string &root, std::string *error);
	void MountMeshArchives(const std::string &configText);
	void MountTextureArchives(const std::string &texdbText);
	void IndexMesh(BpcArchive *archive);
	void IndexTextures(BpcArchive *full, BpcArchive *thumbnail);
	bool ReadLocation(const AssetLocation &where, std::vector<std::uint8_t> &out, std::string *error) const;

	std::string gameRoot_;
	std::string cacheRoot_;
	std::unique_ptr<BpcArchive> common_;
	std::vector<std::unique_ptr<BpcArchive>> meshArchives_;
	std::vector<std::unique_ptr<BpcArchive>> textureArchives_;
	std::unordered_map<std::string, AssetLocation> meshByPath_;
	std::unordered_map<std::string, AssetLocation> models_;
	std::vector<AssetLocation> collisions_;
	std::unordered_map<std::string, AssetLocation> textures_;
	Diagnostics diagnostics_;
};

} // namespace brassets

#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace rw { struct Texture; }

bool BrAssetsInitialise(void);
void BrAssetsShutdown(void);
bool BrAssetsIsActive(void);
bool BrAssetsResolveCommonPath(const char *logicalPath, char *physicalPath, std::size_t capacity);
bool BrAssetsHasModel(const char *name);
bool BrAssetsReadModel(const char *name, std::vector<std::uint8_t> &dff, std::string *error = nullptr);
bool BrAssetsBuildCollisionFile(char *physicalPath, std::size_t capacity);
rw::Texture *BrAssetsFindOrCreateTexture(const char *name);
void BrAssetsLogDiagnostics(void);

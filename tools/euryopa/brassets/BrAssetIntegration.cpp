#include "../euryopa.h"
#include "BrAssetIntegration.h"
#include "AssetManager.h"
#include "BrTexture.h"

#include <algorithm>
#include <cstring>

static brassets::AssetManager gBrAssets;

bool BrAssetsInitialise(void)
{
	char gameRoot[1024], dataRoot[1024], cacheRoot[1200];
	if(!GetGameRootDirectory(gameRoot, sizeof(gameRoot)))
		strcpy(gameRoot, ".");
	if(!GetArianeDataDirectory(dataRoot, sizeof(dataRoot)))
		strcpy(dataRoot, "ariane_data");
	if(snprintf(cacheRoot, sizeof(cacheRoot), "%s/brassets/common", dataRoot) >= (int)sizeof(cacheRoot)){
		log("BR assets: cache path is too long\n");
		return false;
	}
	std::string error;
	if(!gBrAssets.Initialise(gameRoot, cacheRoot, &error)){
		if(error != "common.bpc was not found")
			log("BR assets: %s\n", error.c_str());
		return false;
	}
	BrAssetsLogDiagnostics();
	return true;
}

void BrAssetsShutdown(void)
{
	gBrAssets.Shutdown();
}

bool BrAssetsIsActive(void)
{
	return gBrAssets.IsActive();
}

bool BrAssetsResolveCommonPath(const char *logicalPath, char *physicalPath, std::size_t capacity)
{
	if(!logicalPath || !physicalPath || capacity == 0) return false;
	std::string resolved;
	if(!gBrAssets.ResolveExtractedCommonPath(logicalPath, resolved) || resolved.size() >= capacity)
		return false;
	memcpy(physicalPath, resolved.c_str(), resolved.size() + 1);
	return true;
}

bool BrAssetsHasModel(const char *name)
{
	return name && gBrAssets.HasModel(name);
}

bool BrAssetsReadModel(const char *name, std::vector<std::uint8_t> &dff, std::string *error)
{
	return name && gBrAssets.ReadModel(name, dff, error);
}

bool BrAssetsBuildCollisionFile(char *physicalPath, std::size_t capacity)
{
	if(!physicalPath || capacity == 0 || !gBrAssets.IsActive()) return false;
	if(!GetArianeDataPath(physicalPath, capacity, "brassets/collisions.col") ||
	   !EnsureParentDirectoriesForPath(physicalPath)) return false;
	std::vector<std::uint8_t> bytes;
	std::string error;
	if(!gBrAssets.BuildCollisionArchive(bytes, &error)){
		log("BR collisions: %s\n", error.c_str());
		return false;
	}
	if(bytes.empty()) return false;
	FILE *f = fopen(physicalPath, "wb");
	if(!f) return false;
	bool ok = fwrite(bytes.data(), 1, bytes.size(), f) == bytes.size();
	if(fclose(f) != 0) ok = false;
	if(!ok) log("BR collisions: failed to write %s\n", physicalPath);
	return ok;
}

static bool CompleteMipChain(std::vector<brtex::Mip> &mips)
{
	if(mips.empty()) return false;
	std::uint32_t expectedW = mips[0].w, expectedH = mips[0].h;
	for(std::size_t level = 0; level < mips.size(); ++level){
		const brtex::Mip &mip = mips[level];
		if(mip.w != expectedW || mip.h != expectedH ||
		   mip.rgba.size() != (std::size_t)mip.w * mip.h * 4u) return false;
		expectedW = std::max(1u, expectedW / 2u);
		expectedH = std::max(1u, expectedH / 2u);
	}
	while(mips.back().w > 1 || mips.back().h > 1){
		const brtex::Mip &src = mips.back();
		brtex::Mip dst;
		dst.w = std::max(1u, src.w / 2u);
		dst.h = std::max(1u, src.h / 2u);
		dst.rgba.resize((std::size_t)dst.w * dst.h * 4u);
		for(std::uint32_t y = 0; y < dst.h; ++y) for(std::uint32_t x = 0; x < dst.w; ++x){
			for(std::uint32_t channel = 0; channel < 4; ++channel){
				std::uint32_t sum = 0, samples = 0;
				for(std::uint32_t yy = 0; yy < 2; ++yy) for(std::uint32_t xx = 0; xx < 2; ++xx){
					std::uint32_t sx = x * 2u + xx, sy = y * 2u + yy;
					if(sx < src.w && sy < src.h){ sum += src.rgba[((std::size_t)sy * src.w + sx) * 4u + channel]; ++samples; }
				}
				dst.rgba[((std::size_t)y * dst.w + x) * 4u + channel] = (std::uint8_t)((sum + samples / 2u) / samples);
			}
		}
		mips.push_back(std::move(dst));
	}
	return true;
}

static rw::Raster *CreateRasterWithMips(const std::vector<brtex::Mip> &mips)
{
	if(mips.empty()) return nil;
	rw::Image *probe = rw::Image::create((int32)mips[0].w, (int32)mips[0].h, 32);
	if(!probe) return nil;
	probe->pixels = const_cast<uint8*>(mips[0].rgba.data());
	int32 width, height, depth, format;
	bool formatOk = rw::Raster::imageFindRasterFormat(probe, rw::Raster::TEXTURE, &width, &height, &depth, &format);
	probe->pixels = nil;
	probe->destroy();
	if(!formatOk) return nil;
	if(mips.size() > 1) format |= rw::Raster::MIPMAP;
	rw::Raster *raster = rw::Raster::create(width, height, depth, format);
	if(!raster || raster->getNumLevels() < (int32)mips.size()){
		if(raster) raster->destroy();
		return nil;
	}
	for(std::size_t level = 0; level < mips.size(); ++level){
		const brtex::Mip &mip = mips[level];
		if(!raster->lock((int32)level, rw::Raster::LOCKWRITE | rw::Raster::LOCKNOFETCH)){
			raster->destroy();
			return nil;
		}
		rw::Image *image = rw::Image::create((int32)mip.w, (int32)mip.h, 32);
		if(!image){ raster->unlock((int32)level); raster->destroy(); return nil; }
		image->pixels = const_cast<uint8*>(mip.rgba.data());
		bool copied = raster->setFromImage(image) != nil;
		image->pixels = nil;
		image->destroy();
		raster->unlock((int32)level);
		if(!copied){ raster->destroy(); return nil; }
	}
	return raster;
}

rw::Texture *BrAssetsFindOrCreateTexture(const char *name)
{
	if(!name || !name[0] || !gBrAssets.IsActive()) return nil;
	rw::TexDictionary *dictionary = rw::TexDictionary::getCurrent();
	if(dictionary){
		rw::Texture *existing = dictionary->find(name);
		if(existing) return existing;
		FORLIST(link, dictionary->textures){
			rw::Texture *candidate = rw::Texture::fromDict(link);
			if(candidate && rw::strcmp_ci(candidate->name, name) == 0) return candidate;
		}
	}

	std::vector<std::uint8_t> bytes;
	std::string error;
	if(!gBrAssets.ReadTexture(name, bytes, &error)) return nil;
	brtex::Texture decoded;
	decoded.name = brassets::AssetManager::AssetKey(name);
	if(!brtex::parseBtx(bytes.data(), bytes.size(), decoded, &error) || decoded.mips.empty()){
		log("BR texture %s: %s\n", name, error.c_str());
		return nil;
	}
	if(!CompleteMipChain(decoded.mips)){
		log("BR texture %s: decoded mip chain is inconsistent\n", name);
		return nil;
	}
	rw::Raster *raster = CreateRasterWithMips(decoded.mips);
	if(!raster){
		log("BR texture %s: failed to create mipmapped raster\n", name);
		return nil;
	}
	rw::Texture *texture = rw::Texture::create(raster);
	if(!texture){ raster->destroy(); return nil; }
	strncpy(texture->name, decoded.name.c_str(), sizeof(texture->name) - 1);
	texture->name[sizeof(texture->name) - 1] = '\0';
	texture->mask[0] = '\0';
	texture->setFilter(decoded.mips.size() > 1 ? rw::Texture::LINEARMIPLINEAR : rw::Texture::LINEAR);
	if(dictionary) dictionary->addFront(texture);
	return texture;
}

void BrAssetsLogDiagnostics(void)
{
	if(!gBrAssets.IsActive()) return;
	const brassets::Diagnostics &stats = gBrAssets.Stats();
	log("BR assets: common=%zu mesh archives=%zu entries=%zu models=%zu collisions=%zu animations=%zu texture DBs=%zu textures=%zu\n",
		stats.commonEntries, stats.meshArchives, stats.meshEntries, stats.models,
		stats.collisions, stats.animations, stats.textureDatabases, stats.textures);
	for(const std::string &warning : stats.warnings)
		log("BR assets warning: %s\n", warning.c_str());
}

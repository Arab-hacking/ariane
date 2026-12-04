#include "../brassets/BpcArchive.h"
#include "../brassets/BpcPipeline.h"
#include "../brassets/BrFormats.h"
#include "../brassets/BrTexture.h"

#include <cassert>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

static void U16(std::vector<std::uint8_t> &b, std::uint16_t v)
{
	b.push_back((std::uint8_t)v); b.push_back((std::uint8_t)(v >> 8));
}
static void U32(std::vector<std::uint8_t> &b, std::uint32_t v)
{
	for(int i = 0; i < 4; ++i) b.push_back((std::uint8_t)(v >> (8*i)));
}
static std::uint32_t Crc(const std::vector<std::uint8_t> &data)
{
	std::uint32_t c = 0xFFFFFFFFu;
	for(std::uint8_t byte : data){
		c ^= byte;
		for(int k = 0; k < 8; ++k) c = (c & 1u) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
	}
	return c ^ 0xFFFFFFFFu;
}
struct Item { std::string name; std::vector<std::uint8_t> data; bool deflate; };
static std::vector<std::uint8_t> Zip(const std::vector<Item> &items)
{
	struct Cd { std::string name; std::uint32_t crc, cs, us, off; std::uint16_t method; };
	std::vector<std::uint8_t> out; std::vector<Cd> cd;
	for(const Item &item : items){
		std::vector<std::uint8_t> payload = item.data;
		std::uint16_t method = 0;
		if(item.deflate){
			assert(item.data.size() <= 65535);
			payload.clear(); payload.push_back(1);
			U16(payload, (std::uint16_t)item.data.size());
			U16(payload, (std::uint16_t)~item.data.size());
			payload.insert(payload.end(), item.data.begin(), item.data.end());
			method = 8;
		}
		Cd c = { item.name, Crc(item.data), (std::uint32_t)payload.size(), (std::uint32_t)item.data.size(), (std::uint32_t)out.size(), method };
		cd.push_back(c);
		U32(out, 0x04034B50); U16(out, 20); U16(out, 0); U16(out, method); U16(out, 0); U16(out, 0);
		U32(out, c.crc); U32(out, c.cs); U32(out, c.us); U16(out, (std::uint16_t)c.name.size()); U16(out, 0);
		out.insert(out.end(), c.name.begin(), c.name.end()); out.insert(out.end(), payload.begin(), payload.end());
	}
	std::uint32_t cdOff = (std::uint32_t)out.size();
	for(const Cd &c : cd){
		U32(out, 0x02014B50); U16(out, 20); U16(out, 20); U16(out, 0); U16(out, c.method); U16(out, 0); U16(out, 0);
		U32(out, c.crc); U32(out, c.cs); U32(out, c.us); U16(out, (std::uint16_t)c.name.size()); U16(out, 0); U16(out, 0);
		U16(out, 0); U16(out, 0); U32(out, 0); U32(out, c.off); out.insert(out.end(), c.name.begin(), c.name.end());
	}
	std::uint32_t cdSize = (std::uint32_t)out.size() - cdOff;
	U32(out, 0x06054B50); U16(out, 0); U16(out, 0); U16(out, (std::uint16_t)cd.size()); U16(out, (std::uint16_t)cd.size());
	U32(out, cdSize); U32(out, cdOff); U16(out, 0);
	return out;
}
static void WriteFile(const std::string &path, const std::vector<std::uint8_t> &bytes)
{
	FILE *f = std::fopen(path.c_str(), "wb"); assert(f);
	assert(bytes.empty() || std::fwrite(bytes.data(), 1, bytes.size(), f) == bytes.size());
	assert(std::fclose(f) == 0);
}
static void PutAt(std::vector<std::uint8_t> &v, std::size_t o, std::uint32_t x)
{
	for(int i = 0; i < 4; ++i) v[o+i] = (std::uint8_t)(x >> (8*i));
}
static std::vector<std::uint8_t> RawBtx()
{
	std::vector<std::uint8_t> b(4 + 64 + 4 + 16, 0);
	const std::uint8_t magic[12] = { 0xAB,'K','T','X',' ','1','1',0xBB,'\r','\n',0x1A,'\n' };
	PutAt(b, 0, 0x0A); std::memcpy(b.data()+4, magic, 12); PutAt(b, 16, 0x04030201);
	PutAt(b, 20, 0x1401); PutAt(b, 24, 1); PutAt(b, 28, 0x1908); PutAt(b, 32, 0x8058); PutAt(b, 36, 0x1908);
	PutAt(b, 40, 2); PutAt(b, 44, 2); PutAt(b, 56, 1); PutAt(b, 60, 1); PutAt(b, 68, 16);
	for(int i = 0; i < 16; ++i) b[72+i] = (std::uint8_t)(i*7);
	return b;
}
static std::vector<std::uint8_t> Dxt1Btx()
{
	std::vector<std::uint8_t> b(4 + 64 + 4 + 8, 0);
	const std::uint8_t magic[12] = { 0xAB,'K','T','X',' ','1','1',0xBB,'\r','\n',0x1A,'\n' };
	PutAt(b, 0, 0x0A); std::memcpy(b.data()+4, magic, 12); PutAt(b, 16, 0x04030201);
	PutAt(b, 32, 0x83F1); PutAt(b, 40, 4); PutAt(b, 44, 4); PutAt(b, 56, 1); PutAt(b, 60, 1); PutAt(b, 68, 8);
	b[72] = 0x00; b[73] = 0xF8; // RGB565 red; all selectors use colour zero.
	return b;
}

int main()
{
	const char *cfg = "CDIMAGE mesh\\world.bpc\nEXIT\nCDIMAGE mesh/ignored.bpc\n";
	const char *tdb = "TEXDB textures/Roads\nTEXDB ../bad\n";
	std::vector<Item> items = {
		{ "DATA/CONFIG.DAT", std::vector<std::uint8_t>(cfg, cfg + std::strlen(cfg)), false },
		{ "data/texdb.dat", std::vector<std::uint8_t>(tdb, tdb + std::strlen(tdb)), true }
	};
	std::vector<std::uint8_t> bytes = Zip(items);
	for(std::size_t off = 0; off < bytes.size(); off += 13)
		brassets::BpcArchive::ApplyCommonXor(off, bytes.data()+off, std::min<std::size_t>(13, bytes.size()-off));
	const char *path = "/tmp/ariane_brassets_test.bpc";
	FILE *f = std::fopen(path, "wb"); assert(f); assert(std::fwrite(bytes.data(), 1, bytes.size(), f) == bytes.size()); std::fclose(f);
	brassets::BpcArchive archive; std::string error;
	assert(archive.Open(path, true, &error)); assert(archive.IsXorEncrypted());
	std::vector<std::uint8_t> extracted;
	assert(archive.Extract("data\\config.dat", extracted, &error));
	assert(std::string((char*)extracted.data(), extracted.size()) == cfg);
	assert(archive.Extract("DATA/TEXDB.DAT", extracted, &error));
	assert(std::string((char*)extracted.data(), extracted.size()) == tdb);
	archive.Close();
	// Corrupt one stored payload byte: the catalogue still opens, but CRC must
	// prevent damaged data from escaping the container layer.
	bytes[30 + items[0].name.size()] ^= 0x40;
	f = std::fopen(path, "wb"); assert(f); assert(std::fwrite(bytes.data(), 1, bytes.size(), f) == bytes.size()); std::fclose(f);
	assert(archive.Open(path, true, &error));
	assert(!archive.Extract("data/config.dat", extracted, &error));
	assert(error.find("CRC") != std::string::npos);
	archive.Close();
	std::remove(path);

	// A syntactically valid ZIP must still be rejected when an entry could
	// escape the extraction root.
	std::vector<Item> unsafeItems = { { "../escape.dat", { 1, 2, 3 }, false } };
	WriteFile(path, Zip(unsafeItems));
	assert(!archive.Open(path, false, &error));
	assert(!error.empty());
	std::remove(path);

	auto meshes = bpcpipeline::ParseConfigCdImages(cfg, std::strlen(cfg));
	assert(meshes.size() == 1 && meshes[0] == "mesh/world.bpc");
	auto dbs = bpcpipeline::ParseTexDbManifest(tdb, std::strlen(tdb));
	assert(dbs.size() == 1 && dbs[0] == "textures/Roads");

	std::vector<std::uint8_t> raw = RawBtx(); brtex::Texture texture;
	assert(brtex::parseBtx(raw.data(), raw.size(), texture, &error));
	assert(texture.mips.size() == 1 && texture.mips[0].w == 2 && texture.mips[0].h == 2);
	assert(texture.mips[0].rgba.size() == 16);
	std::vector<std::uint8_t> dxt = Dxt1Btx();
	assert(brtex::parseBtx(dxt.data(), dxt.size(), texture, &error));
	assert(texture.mips.size() == 1 && texture.mips[0].rgba.size() == 64);
	for(std::size_t i = 0; i < texture.mips[0].rgba.size(); i += 4)
		assert(texture.mips[0].rgba[i] == 255 && texture.mips[0].rgba[i+1] == 0 && texture.mips[0].rgba[i+2] == 0 && texture.mips[0].rgba[i+3] == 255);

	// Header bounds must be checked before TEA touches any declared block.
	std::vector<std::uint8_t> badMod(28, 0); PutAt(badMod, 0, br::MOD_MAGIC); PutAt(badMod, 4, 64); PutAt(badMod, 8, 1000);
	std::string warning; std::uint32_t size = br::decryptModInplace(badMod.data(), (std::uint32_t)badMod.size(), &warning, 0);
	assert(size == 0 && !warning.empty());

	std::puts("brassets_tests: all checks passed");
	return 0;
}

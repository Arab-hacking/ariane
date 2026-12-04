"""Source-contract coverage for reVC's common.bpc and streamed assets."""

from pathlib import Path
import unittest

ROOT = Path(__file__).resolve().parents[3]


def function_body(source: str, signature: str) -> str:
    start = source.index(signature)
    brace = source.index("{", start)
    depth = 0
    for index in range(brace, len(source)):
        if source[index] == "{":
            depth += 1
        elif source[index] == "}":
            depth -= 1
            if depth == 0:
                return source[brace + 1:index]
    raise AssertionError(f"unterminated function: {signature}")


class ReVCBpcStreamingTests(unittest.TestCase):
    def test_world_ide_ipl_are_loaded_only_from_common_bpc(self):
        source = (ROOT / "tools/euryopa/fileloader.cpp").read_text()
        body = function_body(source, "LoadReVCWorld(void)")

        self.assertIn('"common.bpc"', body)
        self.assertIn("ReadReVCBpcArchive(zipEntries", body)
        self.assertIn("ExtractReVCBpcEntry(ideEntries[i]", body)
        self.assertIn("ExtractReVCBpcEntry(iplEntries[i]", body)
        self.assertIn("reVC: finished IDE %s", body)
        self.assertNotIn("common.zip", body)
        self.assertNotIn('CollectFilesRecursive("data/maps"', body)
        self.assertNotIn('CollectFilesRecursive("custom/data/maps"', body)

    def test_bpc_reader_decrypts_by_absolute_stream_offset(self):
        source = (ROOT / "tools/euryopa/fileloader.cpp").read_text()
        xor = function_body(source, "ApplyReVCBpcXor(uint64 offset")
        archive = function_body(source, "ReadReVCBpcArchive(std::vector<ReVCZipEntry> &entries")
        extract = function_body(source, "ExtractReVCBpcEntry(const ReVCZipEntry &entry")

        self.assertIn("'1','c','K','1','a','5','U','F','2','t'", xor)
        self.assertIn("archiveSize - tailSize", archive)
        self.assertIn("centralPos", archive)
        self.assertIn("ApplyReVCBpcXor(dataOffset", extract)
        self.assertIn("tinfl_decompress_mem_to_mem", extract)

    def test_revc_ide_uses_its_draw_distance_format_and_extended_model_ids(self):
        source = (ROOT / "tools/euryopa/fileloader.cpp").read_text()
        load_object = function_body(source, "LoadObject(char *line)")
        header = (ROOT / "tools/euryopa/euryopa.h").read_text()

        self.assertIn("gameversion == GAME_SA || gameIsReVC", load_object)
        self.assertIn("NUMOBJECTDEFS = 200000", header)
        load_instance = function_body(source, "\nLoadObjectInstance(char *line)\n")
        self.assertIn("if(isSA() || gameIsReVC)", load_instance)
        load_time_object = function_body(source, "\nLoadTimeObject(char *line)\n")
        self.assertIn("gameIsReVC", load_time_object)
        load_animated_object = function_body(source, "\nLoadAnimatedObject(char *line)\n")
        self.assertIn("!= 6", load_animated_object)
        self.assertIn('"%d %29s %29s %f %d"', load_object)

    def test_revc_lod_setup_avoids_quadratic_name_matching_and_streams_in_batches(self):
        objectdef = (ROOT / "tools/euryopa/objectdef.cpp").read_text()
        setup_lod = function_body(objectdef, "ObjectDef::SetupBigBuilding(int first, int last)")
        cdimage = (ROOT / "tools/euryopa/cdimage.cpp").read_text()
        request = function_body(cdimage, "LoadRequestedObjectBatch(int maxObjects)")
        fileloader = (ROOT / "tools/euryopa/fileloader.cpp").read_text()
        main = (ROOT / "tools/euryopa/euryopa.cpp").read_text()

        self.assertIn("!gameIsReVC", setup_lod)
        self.assertIn("requestedObjects[id]", cdimage)
        self.assertIn("processed < maxObjects", request)
        self.assertIn("LoadRequestedObjectBatch(2)", main)
        self.assertIn("if(isSA() || gameIsReVC)", fileloader)

    def test_mod_is_decrypted_and_normalized_before_rw_stream_read(self):
        source = (ROOT / "tools/euryopa/objectdef.cpp").read_text()
        body = function_body(source, "ReadObjectModelData(ObjectDef *obj")

        self.assertIn("ReadReVCBpcModel", body)
        self.assertIn("br::understandModInplace", body)
        self.assertIn("ReadFileFromImage", body)

    def test_btx_is_decoded_and_served_by_texture_name(self):
        source = (ROOT / "tools/euryopa/txdstore.cpp").read_text()
        body = function_body(source, "LoadReVCBpcTexture(const char *requestedName)")

        self.assertIn("ReadReVCBpcTextureByName", body)
        self.assertIn("brtex::parseBtx", body)
        self.assertIn("brtex::buildTxd", body)
        install = function_body(source, "InstallReVCBpcTexture(const char *name")
        self.assertIn("ReadTxdFromBuffer", install)
        self.assertIn("revcBpcTextureDictionary->addFront", install)
        self.assertIn("revcBpcTexturesByName", source)
        find_cb = function_body(source, "TxdStoreFindCB(const char *name)")
        self.assertIn("FindReVCBpcTexture(name)", find_cb)
        self.assertNotIn("FindTextureCaseInsensitive(revcBpcTextureDictionary", source)

    def test_revc_cpu_assets_are_prepared_off_thread_and_uploaded_incrementally(self):
        source = (ROOT / "tools/euryopa/revcassetstream.cpp").read_text()
        worker = function_body(source, "WorkResult Run(const WorkItem &item)")
        pump = function_body(source, "PumpReVCObjectStreaming(void)")
        cdimage = (ROOT / "tools/euryopa/cdimage.cpp").read_text()
        batch = function_body(cdimage, "LoadRequestedObjectBatch(int maxObjects)")

        self.assertIn("std::thread", source)
        self.assertIn("FileLoader::ReadReVCBpcModel", worker)
        self.assertIn("br::understandModInplace", worker)
        self.assertIn("brtex::parseBtx", worker)
        self.assertIn("brtex::buildTxd", worker)
        self.assertIn("InstallReVCBpcTexture", pump)
        self.assertIn("one GPU-facing RenderWare TXD load per frame", pump)
        self.assertIn("PumpReVCObjectStreaming", batch)
        self.assertIn("PrepareReVCObjectForStreaming", batch)
        self.assertIn("FileLoader::HasReVCBpcModel", batch)
        self.assertIn("maxObjects < NUMOBJECTDEFS", batch)

    def test_config_manifests_drive_mesh_and_texture_archive_indexes(self):
        source = (ROOT / "tools/euryopa/fileloader.cpp").read_text()
        body = function_body(source, "IndexReVCBpcManifests(const std::string &commonPath")

        self.assertIn('ReadReVCManifestEntries(config,"CDIMAGE")', body)
        self.assertIn('ReadReVCManifestEntries(texdb,"TEXDB")', body)
        self.assertIn("IndexReVCBpcAssets(path, encrypted, entries)", body)
        self.assertIn("FindReVCBpcTmbPath", body)
        self.assertIn("PairReVCBpcTextureEntries", body)


if __name__ == "__main__":
    unittest.main()

#include "euryopa.h"
#include "revc/brformats.h"
#include "revc/brtex.h"
#include <condition_variable>
#include <deque>
#include <map>
#include <mutex>
#include <set>
#include <thread>

namespace {

struct TexturePayload {
	std::string name;
	std::vector<uint8> txdBytes;
};

struct WorkItem {
	int id;
	std::string name;
};

struct WorkResult {
	int id;
	bool foundModel;
	bool validModel;
	std::string message;
	std::vector<uint8> modelBytes;
	std::vector<TexturePayload> textures;
	std::vector<std::string> unavailableTextures;
	WorkResult() : id(-1), foundModel(false), validModel(false) {}
};

enum PrepStatus {
	PREP_QUEUED,
	PREP_UPLOADING,
	PREP_READY,
	PREP_FALLBACK,
	PREP_FAILED
};

struct MainThreadPrep {
	PrepStatus status;
	std::string name;
	std::string message;
	std::vector<uint8> modelBytes;
	std::vector<TexturePayload> textures;
	size_t nextTexture;
	MainThreadPrep() : status(PREP_QUEUED), nextTexture(0) {}
};

class ReVCAssetWorker {
	std::mutex mutex;
	std::condition_variable changed;
	std::deque<WorkItem> waiting;
	std::deque<WorkResult> finished;
	bool stopping;
	bool active;
	std::map<std::string, std::vector<uint8> > preparedTextureCache;
	size_t preparedTextureCacheBytes;
	std::thread thread;

	WorkResult Run(const WorkItem &item)
	{
		WorkResult result;
		result.id = item.id;
		if(!FileLoader::ReadReVCBpcModel(item.name.c_str(), result.modelBytes))
			return result;
		result.foundModel = true;
		br::RwFixStats stats;
		if(!br::understandModInplace(result.modelBytes, stats, result.message, true))
			return result;
		result.validModel = true;
		std::vector<std::string> names;
		brtex::collectTextureNames(result.modelBytes.data(), result.modelBytes.size(), names);
		std::set<std::string> seen;
		for(size_t i = 0; i < names.size(); i++){
			if(names[i].empty() || !seen.insert(names[i]).second)
				continue;
			std::map<std::string, std::vector<uint8> >::const_iterator cached = preparedTextureCache.find(names[i]);
			if(cached != preparedTextureCache.end()){
				TexturePayload payload;
				payload.name = names[i];
				payload.txdBytes = cached->second;
				result.textures.push_back(std::move(payload));
				continue;
			}
			std::vector<uint8> btx;
			std::string canonicalName;
			if(!FileLoader::ReadReVCBpcTextureByName(names[i].c_str(), btx, canonicalName) || btx.empty()){
				result.unavailableTextures.push_back(names[i]);
				continue;
			}
			brtex::Texture texture;
			std::string error;
			if(!brtex::parseBtx(btx.data(), btx.size(), texture, &error)){
				result.message += (result.message.empty() ? "" : "; ");
				result.message += "texture " + names[i] + ": " + error;
				result.unavailableTextures.push_back(names[i]);
				continue;
			}
			texture.name = canonicalName;
			std::vector<brtex::Texture> one;
			one.push_back(std::move(texture));
			TexturePayload payload;
			payload.name = canonicalName;
			payload.txdBytes = brtex::buildTxd(one, true);
			if(!payload.txdBytes.empty()){
				const size_t cacheLimit = 32u * 1024u * 1024u;
				if(payload.txdBytes.size() <= 8u * 1024u * 1024u){
					if(preparedTextureCacheBytes + payload.txdBytes.size() > cacheLimit){
						preparedTextureCache.clear();
						preparedTextureCacheBytes = 0;
					}
					preparedTextureCacheBytes += payload.txdBytes.size();
					preparedTextureCache[names[i]] = payload.txdBytes;
				}
				result.textures.push_back(std::move(payload));
			}else
				result.unavailableTextures.push_back(names[i]);
		}
		return result;
	}

	void RunLoop(void)
	{
		for(;;){
			WorkItem item;
			{
				std::unique_lock<std::mutex> lock(mutex);
				changed.wait(lock, [this]{ return stopping || !waiting.empty(); });
				if(stopping)
					return;
				item = std::move(waiting.front());
				waiting.pop_front();
				active = true;
			}
			WorkResult result;
			try { result = Run(item); }
			catch(...) { result.id = item.id; result.foundModel = true; result.message = "background asset preparation failed"; }
			{
				std::lock_guard<std::mutex> lock(mutex);
				active = false;
				finished.push_back(std::move(result));
			}
			changed.notify_all();
		}
	}

public:
	ReVCAssetWorker() : stopping(false), active(false), preparedTextureCacheBytes(0), thread(&ReVCAssetWorker::RunLoop, this) {}
	~ReVCAssetWorker()
	{
		{
			std::lock_guard<std::mutex> lock(mutex);
			stopping = true;
			waiting.clear();
		}
		changed.notify_all();
		if(thread.joinable()) thread.join();
	}
	bool Schedule(int id, const std::string &name)
	{
		std::lock_guard<std::mutex> lock(mutex);
		if(stopping || waiting.size() + finished.size() + (active ? 1u : 0u) >= 6u)
			return false;
		WorkItem item;
		item.id = id;
		item.name = name;
		waiting.push_back(std::move(item));
		changed.notify_one();
		return true;
	}
	bool Pop(WorkResult &result)
	{
		std::lock_guard<std::mutex> lock(mutex);
		if(finished.empty()) return false;
		result = std::move(finished.front());
		finished.pop_front();
		return true;
	}
};

static ReVCAssetWorker&
GetWorker(void)
{
	static ReVCAssetWorker worker;
	return worker;
}

// All entries in this map are touched only by the main/render thread.
static std::map<int, MainThreadPrep> preparations;
static int lastUploadId = -1;

} // namespace

int
PrepareReVCObjectForStreaming(int id, const char *name)
{
	std::map<int, MainThreadPrep>::iterator it = preparations.find(id);
	if(it != preparations.end()){
		switch(it->second.status){
		case PREP_READY:
		case PREP_FALLBACK: return 1;
		case PREP_FAILED: return -1;
		default: return 0;
		}
	}
	if(name == nil || name[0] == '\0')
		return 1;
	if(preparations.size() >= 6 || !GetWorker().Schedule(id, name))
		return 2; // bounded queue full; let the caller retry on a later frame
	MainThreadPrep prep;
	prep.status = PREP_QUEUED;
	prep.name = name;
	preparations[id] = std::move(prep);
	return 0;
}

void
PumpReVCObjectStreaming(void)
{
	WorkResult result;
	while(GetWorker().Pop(result)){
		std::map<int, MainThreadPrep>::iterator it = preparations.find(result.id);
		if(it == preparations.end()) continue;
		MainThreadPrep &prep = it->second;
		if(!result.foundModel){
			prep.status = PREP_FALLBACK;
			RequestObject(result.id);
			continue;
		}
		if(!result.validModel){
			prep.status = PREP_FAILED;
			prep.message = result.message;
			log("reVC: invalid .mod model %s: %s\n", prep.name.c_str(), prep.message.c_str());
			RequestObject(result.id);
			continue;
		}
		prep.status = PREP_UPLOADING;
		prep.modelBytes = std::move(result.modelBytes);
		prep.textures = std::move(result.textures);
		for(size_t i = 0; i < result.unavailableTextures.size(); i++)
			MarkReVCBpcTextureUnavailable(result.unavailableTextures[i].c_str());
		prep.nextTexture = 0;
		if(!result.message.empty())
			log("reVC: .mod %s: %s\n", prep.name.c_str(), result.message.c_str());
	}

	// Parse/upload at most one BPC TXD per rendered frame. File reads, .mod
	// repair, .btx decode and TXD serialization are already off the game thread.
	if(!preparations.empty()){
		std::map<int, MainThreadPrep>::iterator it = preparations.upper_bound(lastUploadId);
		if(it == preparations.end()) it = preparations.begin();
		size_t remaining = preparations.size();
		while(remaining--){
			std::map<int, MainThreadPrep>::iterator current = it++;
			if(it == preparations.end()) it = preparations.begin();
			MainThreadPrep &prep = current->second;
			if(prep.status != PREP_UPLOADING) continue;
			while(prep.nextTexture < prep.textures.size()){
				TexturePayload &payload = prep.textures[prep.nextTexture++];
				if(IsReVCBpcTextureLoaded(payload.name.c_str())){
					std::vector<uint8>().swap(payload.txdBytes);
					continue;
				}
				if(!InstallReVCBpcTexture(payload.name.c_str(), payload.txdBytes.data(), payload.txdBytes.size()))
					MarkReVCBpcTextureUnavailable(payload.name.c_str());
				std::vector<uint8>().swap(payload.txdBytes);
				lastUploadId = current->first;
				return; // one GPU-facing RenderWare TXD load per frame
			}
			std::vector<TexturePayload>().swap(prep.textures);
			prep.status = PREP_READY;
			RequestObject(current->first);
		}
	}
}

bool
TakePreparedReVCModel(int id, std::vector<uint8> &bytes)
{
	std::map<int, MainThreadPrep>::iterator it = preparations.find(id);
	if(it == preparations.end() || it->second.status != PREP_READY || it->second.modelBytes.empty())
		return false;
	bytes = std::move(it->second.modelBytes);
	preparations.erase(it);
	return true;
}

void
ForgetReVCObjectPreparation(int id)
{
	preparations.erase(id);
}

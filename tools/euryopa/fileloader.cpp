#include "euryopa.h"
#include "modloader.h"
#include "miniz/miniz_tinfl.h"
#include <algorithm>
#include <ctime>
#include <functional>
#include <map>
#include <set>
#include <limits.h>
#include <string>
#include <utility>
#include <vector>

#ifdef _WIN32
#include <direct.h>
#include <sys/stat.h>
#include <windows.h>
#else
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

GameFile*
NewGameFile(char *path)
{
	GameFile *f = new GameFile;
	f->name = strdup(path);
	const char *src = ModloaderGetSourcePath(path);
	f->sourcePath = src ? strdup(src) : nil;
	return f;
}

bool
LogicalPathEquals(const char *a, const char *b)
{
	if(a == nil || b == nil)
		return false;
	while(*a || *b){
		char ca = *a++;
		char cb = *b++;
		if(ca == '\\') ca = '/';
		if(cb == '\\') cb = '/';
		if(ca >= 'A' && ca <= 'Z') ca = ca - 'A' + 'a';
		if(cb >= 'A' && cb <= 'Z') cb = cb - 'A' + 'a';
		if(ca != cb)
			return false;
	}
	return true;
}

namespace FileLoader {

GameFile *currentFile;
void LoadObjectInstance(char *line);
static std::vector<std::string> loadedScenePaths;

static bool
SceneWasAlreadyLoaded(const char *filename)
{
	for(size_t i = 0; i < loadedScenePaths.size(); i++)
		if(LogicalPathEquals(loadedScenePaths[i].c_str(), filename))
			return true;
	loadedScenePaths.push_back(filename ? filename : "");
	return false;
}

int
GetLoadedSceneCount(void)
{
	return (int)loadedScenePaths.size();
}

const char*
GetLoadedScenePath(int index)
{
	if(index < 0 || index >= (int)loadedScenePaths.size())
		return nil;
	return loadedScenePaths[index].c_str();
}

void*
DatDesc::get(DatDesc *desc, const char *name)
{
	for(; desc->name[0] != '\0'; desc++){
		size_t len = strlen(desc->name);
		if(strncmp(desc->name, name, len) != 0)
			continue;

		// Mod Loader text files can annotate section markers, for example
		// "inst // Proper Fixes ...". GTA accepts these comments, so match a
		// section when the remaining text is empty or contains only a comment.
		const char *rest = name + len;
		while(isspace((unsigned char)*rest))
			rest++;
		if(*rest == '\0' || *rest == '#' || (rest[0] == '/' && rest[1] == '/'))
			return (void*)desc->handler;
	}
	return (void*)desc->handler;
}

static char*
skipWhite(char *s)
{
	while(isspace(*s))
		s++;
	return s;
}

char*
LoadLine(FILE *f)
{
	static char linebuf[1024];
again:
	if(fgets(linebuf, 1024, f) == nil)
		return nil;
	// remove leading whitespace
	char *s = skipWhite(linebuf);
	// remove trailing whitespace
	int end = strlen(s);
	while(end > 0 && isspace((unsigned char)s[end-1]))
		s[--end] = '\0';
	// convert ',' -> ' '
	for(char *t = s; *t; t++)
		if(*t == ',') *t = ' ';
	// don't return empty lines
	if(*s == '\0')
		goto again;
	return s;
}


static void
LoadDataFileStream(FILE *file, const char *filename, DatDesc *desc)
{
	char *line;
	void (*handler)(char*) = nil;
	log("Loading data file %s\n", filename);
	while(line = LoadLine(file)){
		// Match GTA's text IPL parser: comments never reach a section handler
		// and therefore never consume an instance/LOD ordinal.
		if(line[0] == '#')
			continue;
		void *tmp = DatDesc::get(desc, line);
		if(tmp){
			handler = (void(*)(char*))tmp;
			continue;
		}
		if(handler)
			handler(line);
	}
}

static FILE*
OpenBufferStream(const unsigned char *data, size_t size)
{
	FILE *file = tmpfile();
	if(file == nil)
		return nil;
	if(size && fwrite(data, 1, size, file) != size){
		fclose(file);
		return nil;
	}
	rewind(file);
	return file;
}

void
LoadDataFile(const char *filename, DatDesc *desc)
{
	FILE *file = fopen_ci(filename, "rb");
	if(file == nil)
		return;
	LoadDataFileStream(file, filename, desc);
	fclose(file);
}

void LoadNothing(char *line) { }

static int firstID, lastID;

void
LoadObject(char *line)
{
	int id = -1;
	char model[MODELNAMELEN] = {};
	char txd[MODELNAMELEN] = {};
	int numAtomics = 1;
	float dist[3] = { 0.0f, 0.0f, 0.0f };
	int flags = 0;
	int n;

	// SA first tries its native five-field format, then falls back to the
	// III/VC multi-atomic form when the apparent draw distance is below 4.
	// Stories Map Converter output relies on this compatibility behavior.
	n = sscanf(line, "%d %29s %29s %f %d", &id, model, txd, dist, &flags);
	if((gameversion == GAME_SA || gameIsReVC) && n >= 4 && dist[0] >= 4.0f){
		if(n == 4){
			// Some mods leave editor notes where the flags field should be.
			flags = 0;
		}
	}else{
		// III/VC format, also accepted by SA as a compatibility fallback.
		n = sscanf(line, "%d %29s %29s %d", &id, model, txd, &numAtomics);
		if(n != 4 || numAtomics < 1 || numAtomics > 3){
			log("warning: invalid object definition ignored: %s\n", line);
			return;
		}
		switch(numAtomics){
		case 1:
			n = sscanf(line, "%d %29s %29s %d %f %d",
			           &id, model, txd, &numAtomics, dist, &flags);
			if(n != 6) return;
			break;
		case 2:
			n = sscanf(line, "%d %29s %29s %d %f %f %d",
			           &id, model, txd, &numAtomics, dist, dist+1, &flags);
			if(n != 7) return;
			break;
		case 3:
			n = sscanf(line, "%d %29s %29s %d %f %f %f %d",
			           &id, model, txd, &numAtomics, dist, dist+1, dist+2, &flags);
			if(n != 8) return;
			break;
		}
	}

	ObjectDef *obj = AddObjectDef(id);
	if(obj == nil) return;
	obj->m_type = ObjectDef::ATOMIC;
	strncpy(obj->m_name, model, MODELNAMELEN);
	obj->m_txdSlot = AddTxdSlot(txd);
	obj->m_numAtomics = numAtomics;
	for(n = 0; n < numAtomics; n++)
		obj->m_drawDist[n] = dist[n];
	obj->SetFlags(flags);
	obj->m_isTimed = false;
	if(id > lastID) lastID = id;
	if(id < firstID) firstID = id;

	obj->m_file = currentFile;
}

void
LoadTimeObject(char *line)
{
	int id = -1;
	char model[MODELNAMELEN] = {};
	char txd[MODELNAMELEN] = {};
	int numAtomics = 1;
	float dist[3] = { 0.0f, 0.0f, 0.0f };
	int flags = 0;
	int timeOn = 0, timeOff = 0;
	int n;

	// SA/reVC format, with the III/VC multi-atomic form as fallback.
	n = sscanf(line, "%d %29s %29s %f %d %d %d", &id, model, txd, dist, &flags, &timeOn, &timeOff);
	if(!((gameversion == GAME_SA || gameIsReVC) && n >= 4 && dist[0] >= 4.0f)){
		numAtomics = 0;
		n = sscanf(line, "%d %29s %29s %d", &id, model, txd, &numAtomics);
		if(n != 4 || numAtomics < 1 || numAtomics > 3){
			log("warning: invalid timed object definition ignored: %s\n", line);
			return;
		}
		switch(numAtomics){
		case 1:
			n = sscanf(line, "%d %29s %29s %d %f %d %d %d",
			           &id, model, txd, &numAtomics, dist, &flags, &timeOn, &timeOff);
			if(n != 8) return;
			break;
		case 2:
			n = sscanf(line, "%d %29s %29s %d %f %f %d %d %d",
			           &id, model, txd, &numAtomics, dist, dist+1, &flags, &timeOn, &timeOff);
			if(n != 9) return;
			break;
		case 3:
			n = sscanf(line, "%d %29s %29s %d %f %f %f %d %d %d",
			           &id, model, txd, &numAtomics, dist, dist+1, dist+2, &flags, &timeOn, &timeOff);
			if(n != 10) return;
			break;
		}
	}

	ObjectDef *obj = AddObjectDef(id);
	if(obj == nil) return;
	obj->m_type = ObjectDef::ATOMIC;
	strncpy(obj->m_name, model, MODELNAMELEN);
	obj->m_txdSlot = AddTxdSlot(txd);
	obj->m_numAtomics = numAtomics;
	for(n = 0; n < numAtomics; n++)
		obj->m_drawDist[n] = dist[n];
	obj->SetFlags(flags);
	obj->m_isTimed = true;
	obj->m_timeOn = timeOn;
	obj->m_timeOff = timeOff;
	if(id > lastID) lastID = id;
	if(id < firstID) firstID = id;

	obj->m_file = currentFile;
}

void
LoadAnimatedObject(char *line)
{
	int id = -1;
	char model[MODELNAMELEN] = {};
	char txd[MODELNAMELEN] = {};
	char anim[MODELNAMELEN] = {};
	float dist = 0.0f;
	int flags = 0;

	if(sscanf(line, "%d %29s %29s %29s %f %d", &id, model, txd, anim, &dist, &flags) != 6)
		return;

	ObjectDef *obj = AddObjectDef(id);
	if(obj == nil) return;
	obj->m_type = ObjectDef::CLUMP;
	strncpy(obj->m_name, model, MODELNAMELEN);
	obj->m_txdSlot = AddTxdSlot(txd);
	strncpy(obj->m_animname, anim, MODELNAMELEN);
	obj->m_numAtomics = 1;	// to make the distance code simpler
	obj->m_drawDist[0] = dist;
	obj->SetFlags(flags);

	obj->m_file = currentFile;
}

static int connectionID = -1;

static PathType pathtype;
static int pathID;

void
LoadPathLine(char *line)
{
	int id;
	char model[MODELNAMELEN];
	char type[20];
	PathNode node;

	memset(&node, 0, sizeof(node));
	node.density = 1.0f;
	if(isIII()){
		if(connectionID == -1){
			sscanf(line, "%19s %d %29s", type, &pathID, model);
			pathtype = strcmp(type, "ped") == 0 ? PedPath : CarPath;
			connectionID = 0;
		}else{
			sscanf(line, "%d %d %d %f %f %f %f %d %d",
				&node.type, &node.link, &node.linkType,
				&node.x, &node.y, &node.z, &node.width,
				&node.lanesIn, &node.lanesOut);
//			node.width /= 80.0f;	// unused
			if(++connectionID == 12)
				connectionID = -1;
		}
	}else{
		if(connectionID == -1){
			sscanf(line, "%d %d", &pathtype, &pathID);
			connectionID = 0;
		}else{
			sscanf(line, "%d %d %d %f %f %f %f %d %d %d %d %f %d",
				&node.type, &node.link, &node.linkType,
				&node.x, &node.y, &node.z, &node.width,
				&node.lanesIn, &node.lanesOut,
				&node.speed, &node.flags, &node.density,
				&node.special);
			if(++connectionID == 12)
				connectionID = -1;
		}
	}

	node.x /= 16.0f;
	node.y /= 16.0f;
	node.z /= 16.0f;

	if(connectionID)
		Path::AddNode(pathtype, pathID, node);
}

static int
readString(char *line, char *buf, size_t size)
{
	char *open = strchr(line, '"');
	if(size == 0)
		return 0;
	buf[0] = '\0';
	if(open == nil)
		return -1;
	char *close = strchr(open + 1, '"');
	if(close == nil)
		return -1;
	size_t length = (size_t)(close - open - 1);
	if(length >= size)
		length = size - 1;
	memcpy(buf, open + 1, length);
	buf[length] = '\0';
	return (int)(close + 1 - line);
}

void
Load2dEffect(char *line)
{
	Effect e = {};
	int r = 0, g = 0, b = 0, a = 0;
	int n = 0;

	// no SA support for now
	if(isSA())
		return;

	if(sscanf(line, "%d %f %f %f %d %d %d %d %d%n",
		&e.id, &e.pos.x, &e.pos.y, &e.pos.z,
		&r, &g, &b, &a, &e.type, &n) != 9)
		return;
	e.col.red = r;
	e.col.green = g;
	e.col.blue = b;
	e.col.alpha = a;
	line += n;
	switch(e.type){
	case FX_LIGHT: {
		int consumed = readString(line, e.light.coronaTex, sizeof(e.light.coronaTex));
		if(consumed < 0) return;
		line += consumed;
		consumed = readString(line, e.light.shadowTex, sizeof(e.light.shadowTex));
		if(consumed < 0) return;
		line += consumed;
		sscanf(line, "%f %f %f %f %d %d %d %d %d",
			&e.light.lodDist,
			&e.light.size,
			&e.light.coronaSize,
			&e.light.shadowSize,
			&e.light.shadowAlpha,
			&e.light.flashiness,
			&e.light.reflection,
			&e.light.lensFlareType,
			&e.light.flags);
		break;
	}

	case FX_PARTICLE:
		sscanf(line, "%d %f %f %f %f",
			&e.prtcl.particleType,
			&e.prtcl.dir.x,
			&e.prtcl.dir.y,
			&e.prtcl.dir.z,
			&e.prtcl.size);
		break;

	case FX_LOOKATPOINT:
		sscanf(line, "%d %f %f %f %d",
			&e.look.type,
			&e.look.dir.x,
			&e.look.dir.y,
			&e.look.dir.z,
			&e.look.probability);
		break;

	case FX_PEDQUEUE:
		sscanf(line, "%d %f %f %f %f %f %f",
			&e.queue.type,
			&e.queue.queueDir.x,
			&e.queue.queueDir.y,
			&e.queue.queueDir.z,
			&e.queue.useDir.x,
			&e.queue.useDir.y,
			&e.queue.useDir.z);
		break;
	}
	Effects::AddEffect(e);
}

void
LoadTXDParent(char *line)
{
	char child[MODELNAMELEN] = {}, parent[MODELNAMELEN] = {};

	if(sscanf(line, "%29s %29s", child, parent) != 2)
		return;
	TxdSetParent(child, parent);
}


static std::vector<ObjectInst*> tmpInsts;
static int iplInstCounter;  // tracks instance index within current IPL file

void
LoadObjectInstance(char *line)
{
	using namespace rw;

	// GTA skips commented placement lines entirely. They must not consume an
	// IPL ordinal: every text LOD reference indexes only active inst entries.
	if(line[0] == '#')
		return;

	FileObjectInstance fi = {};
	fi.lod = -1;

	char model[MODELNAMELEN];
	float areaf;
	float sx, sy, sz;
	int n;

	if(isSA() || gameIsReVC){
		n = sscanf(line, "%d %29s %d  %f %f %f  %f %f %f %f  %d",
		           &fi.objectId, model, &fi.area,
		           &fi.position.x, &fi.position.y, &fi.position.z,
		           &fi.rotation.x, &fi.rotation.y, &fi.rotation.z, &fi.rotation.w,
		           &fi.lod);
		if(n != 11){
			log("warning: invalid object instance ignored: %s\n", line);
			tmpInsts.push_back(nil);
			iplInstCounter++;
			return;
		}
	}else{
		n = sscanf(line, "%d %29s %f  %f %f %f  %f %f %f  %f %f %f %f",
		       &fi.objectId, model, &areaf,
		       &fi.position.x, &fi.position.y, &fi.position.z,
		       &sx, &sy, &sz,
		       &fi.rotation.x, &fi.rotation.y, &fi.rotation.z, &fi.rotation.w);
		if(n != 13){
			n = sscanf(line, "%d %29s  %f %f %f  %f %f %f  %f %f %f %f",
			           &fi.objectId, model,
			           &fi.position.x, &fi.position.y, &fi.position.z,
			           &sx, &sy, &sz,
			           &fi.rotation.x, &fi.rotation.y, &fi.rotation.z, &fi.rotation.w);
			if(n != 12){
				log("warning: invalid object instance ignored: %s\n", line);
				return;
			}
			areaf = 0.0f;
		}
		fi.area = areaf;
		fi.lod = -1;
	}

	ObjectDef *obj = GetObjectDef(fi.objectId);
	if(obj == nil){
		log("warning: object %d was never defined\n", fi.objectId);
		tmpInsts.push_back(nil);
		iplInstCounter++;
		return;
	}

	ObjectInst *inst = AddInstance();
	inst->Init(&fi);
	inst->m_iplIndex = iplInstCounter++;

	if(!isSA() && !gameIsReVC && obj->m_isBigBuilding)
		inst->SetupBigBuilding();

	if(isSA() || gameIsReVC)
		tmpInsts.push_back(inst);

	inst->m_file = currentFile;
	SetInstIplFilterKey(inst, currentFile ? currentFile->name : nil);
}

void
LoadZone(char *line)
{
	char name[24];
	char text[24];
	int type;
	CBox box;
	int level;
	int n;
	if(line[0] == '#') return;
	n = sscanf(line, "%23s %d %f %f %f %f %f %f %d %23s",
			name, &type,
			&box.min.x, &box.min.y, &box.min.z,
			&box.max.x, &box.max.y, &box.max.z,
			&level, text);
	if(n == 9)
		// in III we add all zones here to the zones array
		Zones::CreateZone(name, type, box, level, nil);
	else if(n == 10)
		Zones::CreateZone(name, type, box, level, text);
}

void
LoadMapZone(char *line)
{
	// Should only be called from III
	// zones always added to mapzone array
	LoadZone(line);
}

void
LoadCullZone(char *line)
{
	rw::V3d center;
	int flags;
	int wantedLevelDrop;

	wantedLevelDrop = 0;
	if(isSA()){
		float s1x, s1y;
		float s2x, s2y;
		float zmin, zmax;
		rw::Plane mirror;
		if(sscanf(line, "%f %f %f  %f %f %f  %f %f %f  %d  %f %f %f %f",
				&center.x, &center.y, &center.z,
				&s1x, &s1y, &zmin,
				&s2x, &s2y, &zmax,
				&flags,
				&mirror.normal.x, &mirror.normal.y, &mirror.normal.z, &mirror.distance) == 14)
			Zones::AddMirrorAttribZone(center, s1x, s1y, s2x, s2y, zmin, zmax, flags, mirror);
		else{
			sscanf(line, "%f %f %f  %f %f %f  %f %f %f  %d %d",
				&center.x, &center.y, &center.z,
				&s1x, &s1y, &zmin,
				&s2x, &s2y, &zmax,
				&flags, &wantedLevelDrop);
			Zones::AddAttribZone(center, s1x, s1y, s2x, s2y, zmin, zmax, flags);
		}
	}else{
		CBox box;
		sscanf(line, "%f %f %f  %f %f %f  %f %f %f  %d %d",
			&center.x, &center.y, &center.z,
			&box.min.x, &box.min.y, &box.min.z,
			&box.max.x, &box.max.y, &box.max.z,
			&flags, &wantedLevelDrop);
		Zones::AddAttribZone(box, flags, wantedLevelDrop);
	}
}

void
LoadTimeCycleModifier(char *line)
{
	CBox box;
	int farclp;
	int extraCol;
	float extraColIntensity;
	float falloffDist;
	float unused;
	float lodDistMult;

	falloffDist = 100.0f;
	unused = 1.0;
	lodDistMult = 1.0f;
	if(sscanf(line, "%f %f %f  %f %f %f  %d  %d %f  %f %f %f",
			&box.min.x, &box.min.y, &box.min.z,
			&box.max.x, &box.max.y, &box.max.z,
			&farclp,
			&extraCol, &extraColIntensity,
			&falloffDist, &unused, &lodDistMult) < 12)
		lodDistMult = unused;
	Timecycle::AddBox(box, farclp, extraCol, extraColIntensity, falloffDist, lodDistMult);
}

DatDesc zoneDesc[] = {
	{ "end", LoadNothing },
	{ "zone", LoadMapZone },
	{ "", nil }
};

DatDesc ideDesc[] = {
	{ "end", LoadNothing },
	{ "objs", LoadObject },
	{ "tobj", LoadTimeObject },
	{ "hier", LoadNothing },
	{ "cars", LoadNothing },
	{ "peds", LoadNothing },
	{ "path", LoadPathLine },
	{ "2dfx", Load2dEffect },
// VC
	{ "weap", LoadNothing },
// SA
	{ "anim", LoadAnimatedObject },
	{ "txdp", LoadTXDParent },
	{ "", nil }
};

DatDesc iplDesc[] = {
	{ "end", LoadNothing },
	{ "inst", LoadObjectInstance },
	{ "zone", LoadZone },
	{ "cull", LoadCullZone },
	{ "pick", LoadNothing },
	{ "path", LoadPathLine },

	{ "occl", LoadNothing },
	{ "mult", LoadNothing },	// actually no-op
	{ "grge", LoadNothing },
	{ "enex", LoadNothing },
	{ "cars", LoadNothing },
	{ "jump", LoadNothing },
	{ "tcyc", LoadTimeCycleModifier },
	{ "auzo", LoadNothing },
	{ "", nil }
};

static void
LoadObjectTypesFromStream(const char *filename, FILE *stream)
{
	int i;
	firstID = 0x7FFFFFFF;
	lastID = -1;
	LoadDataFileStream(stream, filename, ideDesc);

	/* Finding related models is done per file
	 * but not yet in III */
	if(isIII()){
		firstID = 0;
		lastID = NUMOBJECTDEFS;
	}
	for(i = firstID; i <= lastID; i++)
		if(GetObjectDef(i))
			GetObjectDef(i)->SetupBigBuilding(firstID, lastID);
}

void
LoadObjectTypes(const char *filename)
{
	FILE *file = fopen_ci(filename, "rb");
	if(file == nil)
		return;
	LoadObjectTypesFromStream(filename, file);
	fclose(file);
}

static void
LoadObjectTypesFromBuffer(const char *filename, const unsigned char *data, size_t size)
{
	FILE *stream = OpenBufferStream(data, size);
	if(stream == nil){
		log("warning: cannot stage archive IDE %s\n", filename);
		return;
	}
	LoadObjectTypesFromStream(filename, stream);
	fclose(stream);
}

static void
SetupRelatedIPLs(const char *path, int instArraySlot)
{
	const char *filename, *ext, *s;
	char *t, scenename[256];	// maximum is way less anyway....
	int len;
	int i;
	int numRelated = 0;
	IplDef *ipl;

	filename = strrchr(path, '\\');
	if(filename == nil)
		filename = strrchr(path, '/');
	if(filename == nil)
		filename = path - 1;
	ext = strchr(filename+1, '.');
	if(ext == nil)
		return;
	t = scenename;
	for(s = filename+1; s != ext; s++)
		*t++ = *s;
	*t++ = '\0';
	strcat(scenename, "_stream");
	len = strlen(scenename);

	for(i = 0; i < NUMIPLS; i++){
			ipl = GetIplDef(i);
			if(ipl == nil)
				continue;
			if(rw::strncmp_ci(scenename, ipl->name, len) == 0){
				ipl->instArraySlot = instArraySlot;
				LoadIpl(i, path);
				numRelated++;
			}
		}
	log("SetupRelatedIPLs: %s -> %d streamed IPL(s) using slot %d\n",
	    path, numRelated, instArraySlot);
}

// SA only
void
SetupBigBuildings(void)
{
	int i;
	ObjectInst *inst, *lodinst;
	ObjectDef *obj, *lodobj;

	int numTmpInsts = (int)tmpInsts.size();
	for(i = 0; i < numTmpInsts; i++){
		inst = tmpInsts[i];
		if(inst == nil) continue;	// deleted placeholder
		if(inst->m_lodId < 0)
			inst->m_lod = nil;
		else{
			if(inst->m_lodId >= numTmpInsts){
				inst->m_lod = nil;
				continue;
			}
			lodinst = tmpInsts[inst->m_lodId];
			if(lodinst == nil){
				inst->m_lod = nil;	// LOD was deleted
			}else if(lodinst == inst){
				log("warning: object instance %d uses itself as LOD in %s\n",
				    inst->m_iplIndex, currentFile ? currentFile->name : "(unknown)");
				inst->m_lod = nil;
			}else{
				inst->m_lod = lodinst;
				lodinst->m_numChildren++;
			}
		}
	}

	for(i = 0; i < numTmpInsts; i++){
		inst = tmpInsts[i];
		if(inst == nil) continue;	// deleted placeholder
		obj = GetObjectDef(inst->m_objectId);
		if(obj == nil) continue;
		if(obj->m_isBigBuilding || inst->m_numChildren)
			inst->SetupBigBuilding();
		lodinst = inst->m_lod;
		if(lodinst == nil)
			continue;
		lodobj = GetObjectDef(lodinst->m_objectId);
		if(lodobj == nil) continue;
		if(lodinst->m_numChildren == 1 && obj->m_colModel){
			lodobj->m_colModel = obj->m_colModel;
			lodobj->m_gotChildCol = true;
		}
		if(lodobj->m_colModel == nil)
			log("warning: LOD object %s (%d) has no collision\n", lodobj->m_name, lodobj->m_id);
		if(obj->m_colModel == nil)
			log("warning: object %s (%d) has no collision\n", obj->m_name, obj->m_id);
	}
}

static void
LoadSceneFromStream(const char *filename, FILE *stream, bool loadRelatedStreaming)
{
	// A mod can expose the same IPL through gta.dat and a readme-style
	// Mod Loader addition. Loading it twice duplicates both its text instances
	// and all related streaming IPL instances, including LOD/collision state.
	if(SceneWasAlreadyLoaded(filename)){
		log("LoadScene: skipping duplicate IPL %s\n", filename ? filename : "(null)");
		return;
	}

	tmpInsts.clear();
	iplInstCounter = 0;
	LoadDataFileStream(stream, filename, iplDesc);

	if(isSA() || gameIsReVC){
		int i = -1;
		if(tmpInsts.size()){
			i = AddInstArraySlot((int)tmpInsts.size());
			if(i < 0){
				log("LoadScene: failed to allocate scene slot for %s with %d text inst(s)\n",
				    filename, (int)tmpInsts.size());
				return;
			}
			ObjectInst **ia = GetInstArray(i);
			memcpy(ia, tmpInsts.data(), tmpInsts.size()*sizeof(ObjectInst*));
		}

		if(loadRelatedStreaming)
			SetupRelatedIPLs(filename, i);
		SetupBigBuildings();
	}
}

void
LoadScene(const char *filename, bool loadRelatedStreaming)
{
	FILE *file = fopen_ci(filename, "rb");
	if(file == nil)
		return;
	LoadSceneFromStream(filename, file, loadRelatedStreaming);
	fclose(file);
}

static void
LoadSceneFromBuffer(const char *filename, const unsigned char *data, size_t size)
{
	FILE *stream = OpenBufferStream(data, size);
	if(stream == nil){
		log("warning: cannot stage archive IPL %s\n", filename);
		return;
	}
	LoadSceneFromStream(filename, stream, false);
	fclose(stream);
}

void LoadMapZones(const char *filename) { LoadDataFile(filename, zoneDesc); }

static void
ExtractFilenameParts(const char *path, char *basename, size_t basenameSize, char *ext, size_t extSize)
{
	const char *slash, *dot;
	size_t basenameLen, extLen;

	if(basenameSize > 0)
		basename[0] = '\0';
	if(extSize > 0)
		ext[0] = '\0';
	if(path == nil)
		return;

	slash = strrchr(path, '/');
	const char *backslash = strrchr(path, '\\');
	if(slash == nil || (backslash && backslash > slash))
		slash = backslash;
	slash = slash ? slash + 1 : path;

	dot = strrchr(slash, '.');
	if(dot == nil || dot == slash)
		dot = slash + strlen(slash);

	basenameLen = dot - slash;
	if(basenameSize > 0){
		if(basenameLen >= basenameSize)
			basenameLen = basenameSize-1;
		for(size_t i = 0; i < basenameLen; i++){
			char c = slash[i];
			if(c >= 'A' && c <= 'Z') c = c - 'A' + 'a';
			basename[i] = c;
		}
		basename[basenameLen] = '\0';
	}

	if(*dot == '.')
		dot++;
	else
		dot = "";
	extLen = strlen(dot);
	if(extSize > 0){
		if(extLen >= extSize)
			extLen = extSize-1;
		for(size_t i = 0; i < extLen; i++){
			char c = dot[i];
			if(c >= 'A' && c <= 'Z') c = c - 'A' + 'a';
			ext[i] = c;
		}
		ext[extLen] = '\0';
	}
}

static const char*
ResolveTexDictionaryPath(const char *path)
{
	char basename[64], ext[8];
	const char *resolved = ModloaderGetSourcePath(path);
	if(resolved)
		return resolved;

	ExtractFilenameParts(path, basename, sizeof(basename), ext, sizeof(ext));
	resolved = ModloaderFindOverride(basename, ext);
	if(resolved)
		return resolved;

	return getPath(path);
}

rw::TexDictionary*
LoadTexDictionary(const char *path)
{
	using namespace rw;

	StreamFile stream;
	TexDictionary *txd = nil;
	if(stream.open(ResolveTexDictionaryPath(path), "rb")){
		if(findChunk(&stream, rw::ID_TEXDICTIONARY, nil, nil)){
			txd = TexDictionary::streamRead(&stream);
			ConvertTxd(txd);
		}
		stream.close();
	}
	if(txd == nil)
		txd = TexDictionary::create();
	return txd;
}

static void
AddTexDictionaries(rw::TexDictionary *dst, rw::TexDictionary *src)
{
	FORLIST(lnk, src->textures)
		dst->addFront(rw::Texture::fromDict(lnk));
}

void
LoadCollisionFile(const char *path)
{
	FILE *f;
	ColFileHeader colfile;
	int version;
	uint8 *buffer;
	ObjectDef *obj;
 
	f = fopen_ci(path, "rb");
	if(f == nil)
		return;
	while(fread(&colfile, 1, 8, f)){
		version = 0;
		switch(colfile.fourcc){
		case 0x4C4C4F43:	// COLL
			version = 1;
			break;
		case 0x324C4F43:	// COL2
			version = 2;
			break;
		case 0x334C4F43:	// COL3
			version = 3;
			break;
		case 0x344C4F43:	// COL4
			version = 4;
			break;
		default:
			fclose(f);
			return;
		}
		fread(colfile.name, 1, 24, f);
		buffer = rwNewT(uint8, colfile.modelsize-24, 0);
		fread(buffer, 1, colfile.modelsize-24, f);

		obj = GetObjectDef(colfile.name, nil);
		if(obj){
			CColModel *col = new CColModel;
			strncpy(col->name, colfile.name, 24);
			col->file = currentFile;
			obj->m_colModel = col;
			switch(version){
			case 1: ReadColModel(col, buffer, colfile.modelsize-24); break;
			case 2: ReadColModelVer2(col, buffer, colfile.modelsize-24); break;
			case 3: ReadColModelVer3(col, buffer, colfile.modelsize-24); break;
			case 4: ReadColModelVer4(col, buffer, colfile.modelsize-24); break;
			default:
				printf("unknown COL version %d\n", version);
				obj->m_colModel = nil;
			}
		}else
			printf("Couldn't find object %s for collision\n", colfile.name);

		rwFree(buffer);
	}
	fclose(f);
}

static bool haveFinishedDefinitions;

static bool
HasExtension(const std::string &path, const char *extension)
{
	size_t pathLen = path.size();
	size_t extLen = strlen(extension);
	if(pathLen < extLen)
		return false;
	return rw::strncmp_ci(path.c_str() + pathLen - extLen, extension, extLen) == 0;
}

static void
CollectFilesRecursive(const std::string &directory, const char *extension,
                      std::vector<std::string> &files)
{
#ifdef _WIN32
	std::string pattern = directory + "/*";
	WIN32_FIND_DATAA entry;
	HANDLE search = FindFirstFileA(pattern.c_str(), &entry);
	if(search == INVALID_HANDLE_VALUE)
		return;
	do {
		if(strcmp(entry.cFileName, ".") == 0 || strcmp(entry.cFileName, "..") == 0)
			continue;
		std::string path = directory + "/" + entry.cFileName;
		if(entry.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
			CollectFilesRecursive(path, extension, files);
		else if(HasExtension(path, extension))
			files.push_back(path);
	} while(FindNextFileA(search, &entry));
	FindClose(search);
#else
	DIR *dir = opendir(directory.c_str());
	if(dir == nil)
		return;
	struct dirent *entry;
	while((entry = readdir(dir)) != nil){
		if(strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0)
			continue;
		std::string path = directory + "/" + entry->d_name;
		struct stat info;
		if(stat(path.c_str(), &info) != 0)
			continue;
		if(S_ISDIR(info.st_mode))
			CollectFilesRecursive(path, extension, files);
		else if(S_ISREG(info.st_mode) && HasExtension(path, extension))
			files.push_back(path);
	}
	closedir(dir);
#endif
}

struct ReVCZipEntry {
	std::string name;
	uint16 method;
	uint16 flags;
	uint32 crc32;
	uint64 compressedSize;
	uint64 uncompressedSize;
	uint64 localHeaderOffset;
};

struct ReVCBpcAsset {
	std::string archivePath;
	bool encrypted;
	ReVCZipEntry entry;
};

static std::map<std::string, ReVCBpcAsset> revcBpcModels;
static std::map<std::string, ReVCBpcAsset> revcBpcTextureByName;

static void
ApplyReVCBpcXor(uint64 offset, unsigned char *data, size_t size)
{
	static const unsigned char key[20] = {
		'1','c','K','1','a','5','U','F','2','t','U','8','*','G','2','l','W','#','&','%'
	};
	for(size_t i = 0; i < size; i++)
		data[i] ^= key[(offset + i) % sizeof(key)];
}

static uint16
ReadLE16(const unsigned char *p)
{
	return (uint16)(p[0] | ((uint16)p[1] << 8));
}

static uint32
ReadLE32(const unsigned char *p)
{
	return (uint32)p[0] | ((uint32)p[1] << 8) |
	       ((uint32)p[2] << 16) | ((uint32)p[3] << 24);
}

static uint64
ReadLE64(const unsigned char *p)
{
	return (uint64)ReadLE32(p) | ((uint64)ReadLE32(p + 4) << 32);
}

static bool
SeekZipFile(FILE *file, uint64 offset)
{
#ifdef _WIN32
	if(offset > (uint64)LLONG_MAX) return false;
	return _fseeki64(file, (__int64)offset, SEEK_SET) == 0;
#else
	if(offset > (uint64)LONG_MAX) return false;
	return fseek(file, (long)offset, SEEK_SET) == 0;
#endif
}

static uint64
ZipFileSize(FILE *file)
{
#ifdef _WIN32
	if(_fseeki64(file, 0, SEEK_END) != 0) return 0;
	__int64 size = _ftelli64(file);
#else
	if(fseek(file, 0, SEEK_END) != 0) return 0;
	long size = ftell(file);
#endif
	return size < 0 ? 0 : (uint64)size;
}

static std::string
NormalizeZipPath(const std::string &path)
{
	std::string normalized;
	normalized.reserve(path.size());
	for(size_t i = 0; i < path.size(); i++){
		char c = path[i] == '\\' ? '/' : path[i];
		if(c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
		normalized.push_back(c);
	}
	return normalized;
}

static bool
ReadReVCBpcArchive(std::vector<ReVCZipEntry> &entries, const char *archivePath,
                  bool allowXor, bool *outXor)
{
	if(outXor) *outXor = false;
	FILE *file = fopen_ci(archivePath, "rb");
	if(file == nil)
		return false;
	uint64 archiveSize = ZipFileSize(file);
	if(archiveSize < 22){ fclose(file); return false; }
	const size_t tailSize = (size_t)min((uint64)65557, archiveSize);
	std::vector<unsigned char> tail(tailSize);
	if(!SeekZipFile(file, archiveSize - tailSize) ||
	   fread(tail.data(), 1, tail.size(), file) != tail.size()){
		fclose(file); return false;
	}
	bool useXor = false;
	size_t eocd = tail.size();
	auto findEocd = [&tail](size_t &found) {
		found = tail.size();
		for(size_t i = tail.size() - 22 + 1; i-- > 0;){
			if(ReadLE32(&tail[i]) != 0x06054B50) continue;
			uint16 commentSize = ReadLE16(&tail[i + 20]);
			if(i + 22 + commentSize == tail.size()) { found = i; return true; }
		}
		return false;
	};
	if(!findEocd(eocd) && allowXor){
		ApplyReVCBpcXor(archiveSize - tailSize, tail.data(), tail.size());
		useXor = true;
		if(!findEocd(eocd)) { fclose(file); return false; }
	}
	if(eocd == tail.size()) { fclose(file); return false; }
	if(outXor) *outXor = useXor;
	uint64 centralSize = ReadLE32(&tail[eocd + 12]);
	uint64 centralOffset = ReadLE32(&tail[eocd + 16]);
	uint64 entryCount = ReadLE16(&tail[eocd + 10]);
	bool needsZip64 = ReadLE16(&tail[eocd + 4]) == 0xFFFF ||
	                  ReadLE16(&tail[eocd + 6]) == 0xFFFF ||
	                  ReadLE16(&tail[eocd + 8]) == 0xFFFF ||
	                  ReadLE16(&tail[eocd + 10]) == 0xFFFF ||
	                  ReadLE32(&tail[eocd + 12]) == 0xFFFFFFFF ||
	                  ReadLE32(&tail[eocd + 16]) == 0xFFFFFFFF;
	if(needsZip64){
		uint64 eocdAbsolute = archiveSize - tailSize + eocd;
		if(eocdAbsolute < 20 || !SeekZipFile(file, eocdAbsolute - 20)) { fclose(file); return false; }
		unsigned char locator[20];
		if(fread(locator, 1, sizeof(locator), file) != sizeof(locator)){ fclose(file); return false; }
		if(useXor) ApplyReVCBpcXor(eocdAbsolute - 20, locator, sizeof(locator));
		if(ReadLE32(locator) != 0x07064B50 || ReadLE32(locator + 4) != 0 ||
		   ReadLE32(locator + 16) != 1){ fclose(file); return false; }
		uint64 zip64Offset = ReadLE64(locator + 8);
		unsigned char zip64End[56];
		if(!SeekZipFile(file, zip64Offset) ||
		   fread(zip64End, 1, sizeof(zip64End), file) != sizeof(zip64End)){
			fclose(file); return false;
		}
		if(useXor) ApplyReVCBpcXor(zip64Offset, zip64End, sizeof(zip64End));
		if(ReadLE32(zip64End) != 0x06064B50 || ReadLE64(zip64End + 4) < 44 ||
		   ReadLE32(zip64End + 16) != 0 || ReadLE32(zip64End + 20) != 0 ||
		   ReadLE64(zip64End + 24) != ReadLE64(zip64End + 32)){
			fclose(file); return false;
		}
		entryCount = ReadLE64(zip64End + 32);
		centralSize = ReadLE64(zip64End + 40);
		centralOffset = ReadLE64(zip64End + 48);
	}else if(ReadLE16(&tail[eocd + 4]) != 0 || ReadLE16(&tail[eocd + 6]) != 0 ||
	         ReadLE16(&tail[eocd + 8]) != ReadLE16(&tail[eocd + 10])){
		fclose(file); return false;
	}
	if(entryCount > 250000 || centralOffset > archiveSize ||
	   centralSize > archiveSize - centralOffset || !SeekZipFile(file, centralOffset)){
		fclose(file); return false;
	}
	uint64 centralEnd = centralOffset + centralSize;
	uint64 centralPos = centralOffset;
	for(uint64 i = 0; i < entryCount; i++){
		unsigned char header[46];
		if(fread(header, 1, sizeof(header), file) != sizeof(header)) break;
		if(useXor) ApplyReVCBpcXor(centralPos, header, sizeof(header));
		centralPos += sizeof(header);
		if(ReadLE32(header) != 0x02014B50) break;
		uint16 nameSize = ReadLE16(header + 28);
		uint16 extraSize = ReadLE16(header + 30);
		uint16 commentSize = ReadLE16(header + 32);
		uint16 diskStart = ReadLE16(header + 34);
		ReVCZipEntry entry;
		entry.flags = ReadLE16(header + 8);
		entry.method = ReadLE16(header + 10);
		entry.crc32 = ReadLE32(header + 16);
		entry.compressedSize = ReadLE32(header + 20);
		entry.uncompressedSize = ReadLE32(header + 24);
		entry.localHeaderOffset = ReadLE32(header + 42);
		std::vector<char> name(nameSize + 1, '\0');
		std::vector<unsigned char> extra(extraSize);
		if(nameSize && fread(name.data(), 1, nameSize, file) != nameSize) break;
		if(useXor && nameSize) ApplyReVCBpcXor(centralPos, (unsigned char*)name.data(), nameSize);
		centralPos += nameSize;
		if(extraSize && fread(extra.data(), 1, extraSize, file) != extraSize) break;
		if(useXor && extraSize) ApplyReVCBpcXor(centralPos, extra.data(), extraSize);
		centralPos += extraSize;
		if(commentSize && fseek(file, commentSize, SEEK_CUR) != 0) break;
		centralPos += commentSize;
		if(diskStart != 0 && diskStart != 0xFFFF) continue;
		bool needUncompressed = entry.uncompressedSize == 0xFFFFFFFF;
		bool needCompressed = entry.compressedSize == 0xFFFFFFFF;
		bool needOffset = entry.localHeaderOffset == 0xFFFFFFFF;
		if(needUncompressed || needCompressed || needOffset || diskStart == 0xFFFF){
			size_t pos = 0;
			bool validZip64 = false;
			while(pos + 4 <= extra.size()){
				uint16 id = ReadLE16(&extra[pos]);
				uint16 length = ReadLE16(&extra[pos + 2]);
				pos += 4;
				if(pos + length > extra.size()) break;
				if(id == 1){
					size_t field = pos;
					bool fieldsFit = true;
					if(needUncompressed){ if(field + 8 > pos + length) fieldsFit = false; else { entry.uncompressedSize = ReadLE64(&extra[field]); field += 8; } }
					if(fieldsFit && needCompressed){ if(field + 8 > pos + length) fieldsFit = false; else { entry.compressedSize = ReadLE64(&extra[field]); field += 8; } }
					if(fieldsFit && needOffset){ if(field + 8 > pos + length) fieldsFit = false; else { entry.localHeaderOffset = ReadLE64(&extra[field]); field += 8; } }
					if(fieldsFit && diskStart == 0xFFFF && (field + 4 > pos + length || ReadLE32(&extra[field]) != 0))
						fieldsFit = false;
					validZip64 = fieldsFit;
					break;
				}
				pos += length;
			}
			if(!validZip64) continue;
		}
		entry.name.assign(name.data(), nameSize);
		std::string normalized = NormalizeZipPath(entry.name);
		if(((normalized.compare(0, 5, "data/") == 0 || normalized.compare(0, 5, "maps/") == 0) &&
		    (HasExtension(normalized, ".ide") || HasExtension(normalized, ".ipl"))) ||
		   normalized == "data/config.dat" || normalized == "data/texdb.dat" ||
		   HasExtension(normalized, ".mod") || HasExtension(normalized, ".btx"))
			entries.push_back(entry);
		uint64 position = 0;
#ifdef _WIN32
		__int64 current = _ftelli64(file);
#else
		long current = ftell(file);
#endif
		if(current < 0) break;
		position = (uint64)current;
		if(position > centralEnd) break;
	}
	fclose(file);
	std::sort(entries.begin(), entries.end(), [](const ReVCZipEntry &a, const ReVCZipEntry &b) {
		return NormalizeZipPath(a.name) < NormalizeZipPath(b.name);
	});
	return true;
}

static uint32
ReVCZipCrc32(const unsigned char *data, size_t size)
{
	uint32 crc = 0xFFFFFFFF;
	for(size_t i = 0; i < size; i++){
		crc ^= data[i];
		for(int bit = 0; bit < 8; bit++)
			crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
	}
	return ~crc;
}

static bool
ExtractReVCBpcEntry(const ReVCZipEntry &entry, std::vector<unsigned char> &output,
                    const char *archivePath, bool useXor)
{
	const size_t maxMapFileSize = 256u * 1024u * 1024u;
	if((entry.flags & 1) != 0 || entry.uncompressedSize > maxMapFileSize ||
	   entry.compressedSize > maxMapFileSize)
		return false;
	FILE *file = fopen_ci(archivePath, "rb");
	if(file == nil)
		return false;
	if(!SeekZipFile(file, entry.localHeaderOffset)){ fclose(file); return false; }
	unsigned char header[30];
	if(fread(header, 1, sizeof(header), file) != sizeof(header)){ fclose(file); return false; }
	if(useXor) ApplyReVCBpcXor(entry.localHeaderOffset, header, sizeof(header));
	if(ReadLE32(header) != 0x04034B50){ fclose(file); return false; }
	uint16 nameSize = ReadLE16(header + 26);
	uint16 extraSize = ReadLE16(header + 28);
	uint64 dataOffset = entry.localHeaderOffset + 30 + nameSize + extraSize;
	if(dataOffset < entry.localHeaderOffset || !SeekZipFile(file, dataOffset)){
		fclose(file); return false;
	}
	std::vector<unsigned char> compressed((size_t)entry.compressedSize);
	if(!compressed.empty() && fread(compressed.data(), 1, compressed.size(), file) != compressed.size()){
		fclose(file); return false;
	}
	if(useXor && !compressed.empty())
		ApplyReVCBpcXor(dataOffset, compressed.data(), compressed.size());
	fclose(file);
	output.resize(entry.uncompressedSize);
	if(output.empty())
		return entry.method == 0 && entry.compressedSize == 0 && entry.crc32 == 0;
	if(entry.method == 0){
		if(entry.compressedSize != entry.uncompressedSize) return false;
		memcpy(output.data(), compressed.data(), output.size());
		return ReVCZipCrc32(output.data(), output.size()) == entry.crc32;
	}
	if(entry.method != 8) return false;
	size_t decoded = tinfl_decompress_mem_to_mem(output.data(), output.size(),
		compressed.data(), compressed.size(), TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF);
	return decoded == output.size() && ReVCZipCrc32(output.data(), output.size()) == entry.crc32;
}


static std::string
ReVCBpcStem(const std::string &name)
{
	std::string normalized = NormalizeZipPath(name);
	size_t slash = normalized.find_last_of('/');
	size_t dot = normalized.find_last_of('.');
	if(dot != std::string::npos && (slash == std::string::npos || dot > slash))
		normalized.resize(dot);
	return normalized;
}

static std::string
ReVCBpcTextureName(const std::string &path)
{
	std::string key=ReVCBpcStem(path);
	size_t slash=key.find_last_of('/'); if(slash!=std::string::npos) key.erase(0,slash+1);
	size_t dot=key.find_last_of('.');
	if(dot!=std::string::npos){
		std::string ext=key.substr(dot+1);
		if(ext=="png" || ext=="jpg" || ext=="jpeg" || ext=="bmp" || ext=="tga" || ext=="dds")
			key.resize(dot);
	}
	return key;
}

static void
IndexReVCBpcTextureName(const std::string &name, const ReVCBpcAsset &asset)
{
	if(name.empty()) return;
	if(revcBpcTextureByName.find(name)==revcBpcTextureByName.end())
		revcBpcTextureByName[name]=asset;
	if(name.size()>31){
		std::string alias=name.substr(0,31);
		if(revcBpcTextureByName.find(alias)==revcBpcTextureByName.end())
			revcBpcTextureByName[alias]=asset;
	}
}

static void
IndexReVCBpcAssets(const std::string &archivePath, bool encrypted,
                   const std::vector<ReVCZipEntry> &entries)
{
	for(size_t i = 0; i < entries.size(); i++){
		std::string normalized = NormalizeZipPath(entries[i].name);
		ReVCBpcAsset asset;
		asset.archivePath = archivePath;
		asset.encrypted = encrypted;
		asset.entry = entries[i];
		if(HasExtension(normalized, ".mod")){
			std::string key = ReVCBpcStem(normalized);
			size_t slash = key.find_last_of('/');
			if(slash != std::string::npos) key.erase(0, slash+1);
			if(revcBpcModels.find(key) == revcBpcModels.end())
				revcBpcModels[key] = asset;
		}else if(HasExtension(normalized, ".btx")){
			std::string textureName = ReVCBpcTextureName(normalized);
			IndexReVCBpcTextureName(textureName, asset);
		}
	}
}

static std::string
FindReVCBpcPath(const std::string &relative, bool textureDb)
{
	std::vector<std::string> candidates;
	std::string rel = relative;
	for(size_t i = 0; i < rel.size(); i++) if(rel[i] == '\\') rel[i] = '/';
	while(rel.compare(0, 2, "./") == 0) rel.erase(0, 2);
	if(rel.empty() || rel[0] == '/' || rel.find("../") != std::string::npos || rel.find(':') != std::string::npos)
		return std::string();
	if(textureDb){
		std::string base = rel;
		const char *suffixes[] = {".astc.bpc.tmb", ".etc2.bpc.tmb", ".dxt.bpc.tmb", ".pvrtc.bpc.tmb", ".bpc.tmb", ".astc.bpc", ".etc2.bpc", ".dxt.bpc", ".pvrtc.bpc", ".bpc", ".tmb"};
		for(size_t s = 0; s < sizeof(suffixes)/sizeof(suffixes[0]); s++){
			std::string suff(suffixes[s]);
			if(base.size() >= suff.size() && NormalizeZipPath(base.substr(base.size()-suff.size())) == suff){
				base.resize(base.size()-suff.size()); break;
			}
		}
		std::vector<std::string> suffixOrder = {".astc.bpc", ".etc2.bpc", ".dxt.bpc", ".pvrtc.bpc", ".bpc"};
		for(size_t i = 0; i < suffixOrder.size(); i++){
			if(base.compare(0, 4, "zip/") == 0){
				candidates.push_back(base + suffixOrder[i]);
				candidates.push_back("custom/" + base + suffixOrder[i]);
			}else{
				candidates.push_back("zip/" + base + suffixOrder[i]);
				candidates.push_back("custom/zip/" + base + suffixOrder[i]);
				candidates.push_back(base + suffixOrder[i]);
				candidates.push_back("custom/" + base + suffixOrder[i]);
			}
		}
	}else{
		if(rel.compare(0, 4, "zip/") == 0){
			candidates.push_back(rel);
			candidates.push_back("custom/" + rel);
		}else{
			candidates.push_back("zip/" + rel);
			candidates.push_back("custom/zip/" + rel);
		}
		candidates.push_back(rel);
		candidates.push_back("custom/" + rel);
		if(rel.compare(0, 5, "mesh/") != 0){
			candidates.push_back("zip/mesh/" + rel);
			candidates.push_back("custom/zip/mesh/" + rel);
		}
	}
	for(size_t i = 0; i < candidates.size(); i++){
		FILE *f = fopen_ci(candidates[i].c_str(), "rb");
		if(f){ fclose(f); return candidates[i]; }
	}
	return std::string();
}

static std::string
FindReVCBpcTmbPath(const std::string &relative)
{
	std::string base=relative;
	for(size_t i=0; i<base.size(); i++) if(base[i]=='\\') base[i]='/';
	const char *suffixes[]={".astc.bpc.tmb", ".etc2.bpc.tmb", ".dxt.bpc.tmb", ".pvrtc.bpc.tmb", ".bpc.tmb", ".tmb"};
	for(size_t i=0; i<sizeof(suffixes)/sizeof(suffixes[0]); i++){
		std::string suff=suffixes[i];
		if(base.size()>=suff.size() && NormalizeZipPath(base.substr(base.size()-suff.size()))==suff){
			base.resize(base.size()-suff.size()); break;
		}
	}
	std::vector<std::string> candidates;
	const char *formats[]={".astc.bpc.tmb", ".etc2.bpc.tmb", ".dxt.bpc.tmb", ".pvrtc.bpc.tmb", ".bpc.tmb"};
	for(size_t i=0; i<sizeof(formats)/sizeof(formats[0]); i++){
		if(base.compare(0,4,"zip/")==0){
			candidates.push_back(base+formats[i]);
			candidates.push_back("custom/"+base+formats[i]);
		}else{
			candidates.push_back("zip/"+base+formats[i]);
			candidates.push_back("custom/zip/"+base+formats[i]);
			candidates.push_back(base+formats[i]);
			candidates.push_back("custom/"+base+formats[i]);
		}
	}
	for(size_t i=0; i<candidates.size(); i++){
		FILE *f=fopen_ci(candidates[i].c_str(),"rb");
		if(f){ fclose(f); return candidates[i]; }
	}
	return std::string();
}

static std::string
StripAllReVCBpcExtensions(const std::string &raw)
{
	std::string path=NormalizeZipPath(raw);
	size_t slash=path.find_last_of('/');
	size_t dot=path.find('.', slash==std::string::npos ? 0 : slash+1);
	if(dot!=std::string::npos) path.resize(dot);
	return path;
}

static void
PairReVCBpcTextureEntries(const std::string &fullPath, bool fullXor,
                          const std::vector<ReVCZipEntry> &fullEntries,
                          const std::vector<ReVCZipEntry> &tmbEntries)
{
	std::map<std::string, ReVCBpcAsset> fullByName, fullByStem;
	for(size_t i=0; i<fullEntries.size(); i++){
		if(!HasExtension(fullEntries[i].name,".btx")) continue;
		ReVCBpcAsset src;
		src.archivePath=fullPath; src.encrypted=fullXor; src.entry=fullEntries[i];
		std::string path=NormalizeZipPath(fullEntries[i].name);
		fullByName[path]=src;
		std::string stem=ReVCBpcStem(path);
		size_t slash=stem.find_last_of('/'); if(slash!=std::string::npos) stem.erase(0,slash+1);
		if(fullByStem.find(stem)==fullByStem.end()) fullByStem[stem]=src;
	}
	for(size_t i=0; i<tmbEntries.size(); i++){
		if(!HasExtension(tmbEntries[i].name,".btx")) continue;
		std::string texturePath=StripAllReVCBpcExtensions(tmbEntries[i].name);
		if(texturePath.empty()) continue;
		ReVCBpcAsset asset;
		std::map<std::string, ReVCBpcAsset>::const_iterator found=fullByName.find(texturePath+".btx");
		if(found!=fullByName.end())
			asset=found->second;
		else{
			std::string stem=ReVCBpcStem(tmbEntries[i].name);
			size_t slash=stem.find_last_of('/'); if(slash!=std::string::npos) stem.erase(0,slash+1);
			std::map<std::string, ReVCBpcAsset>::const_iterator byStem=fullByStem.find(stem);
			if(byStem==fullByStem.end()) continue;
			asset=byStem->second;
		}
		std::string key=ReVCBpcTextureName(tmbEntries[i].name);
		IndexReVCBpcTextureName(key,asset);
	}
}

static std::vector<std::string>
ReadReVCManifestEntries(const std::vector<unsigned char> &bytes, const char *directive)
{
	std::vector<std::string> paths;
	if(bytes.empty()) return paths;
	std::string want = directive;
	for(size_t i = 0; i < want.size(); i++) want[i] = (char)toupper((unsigned char)want[i]);
	size_t pos = 0;
	while(pos < bytes.size()){
		size_t end = pos;
		while(end < bytes.size() && bytes[end] != '\n') end++;
		std::string line((const char*)&bytes[pos], end-pos);
		pos = end + (end < bytes.size());
		for(size_t i=0; i<line.size(); i++){
			if(line[i]=='#' || line[i]==';' || (line[i]=='/' && i+1<line.size() && line[i+1]=='/')){ line.resize(i); break; }
		}
		size_t first=line.find_first_not_of(" \t\r");
		if(first==std::string::npos) continue;
		size_t sep=line.find_first_of(" \t\r", first);
		std::string key=line.substr(first, sep==std::string::npos ? std::string::npos : sep-first);
		for(size_t i=0; i<key.size(); i++) key[i]=(char)toupper((unsigned char)key[i]);
		if(key=="EXIT") break;
		if(key!=want || sep==std::string::npos) continue;
		size_t arg=line.find_first_not_of(" \t\r", sep);
		if(arg==std::string::npos) continue;
		std::string path=line.substr(arg);
		if(!path.empty() && path[0]=='\"'){
			size_t close=path.find('\"',1);
			if(close==std::string::npos) continue;
			path=path.substr(1,close-1);
		}else{
			size_t ws=path.find_first_of(" \t\r;");
			if(ws!=std::string::npos) path.resize(ws);
		}
		if(path.empty() || path[0]=='/' || path.find("..")!=std::string::npos || path.find(':')!=std::string::npos) continue;
		paths.push_back(path);
	}
	return paths;
}


static std::vector<ReVCZipEntry>
OrderReVCWorldEntries(const std::vector<ReVCZipEntry> &entries,
                      const std::vector<unsigned char> &config, const char *directive)
{
	std::vector<ReVCZipEntry> ordered;
	std::vector<std::string> paths = ReadReVCManifestEntries(config, directive);
	std::set<std::string> emitted;
	for(size_t i = 0; i < paths.size(); i++){
		std::string key = NormalizeZipPath(paths[i]);
		if(key.compare(0, 6, "maps/") == 0) key = "data/" + key;
			for(size_t e = 0; e < entries.size(); e++){
			std::string entryKey = NormalizeZipPath(entries[e].name);
			if(entryKey.compare(0, 5, "maps/") == 0) entryKey = "data/" + entryKey;
			if(entryKey == key && emitted.insert(key).second){
				ordered.push_back(entries[e]);
				break;
			}
		}
	}
	if(ordered.empty()){
		for(size_t e = 0; e < entries.size(); e++)
			if(HasExtension(entries[e].name, directive[0] == 'I' && directive[1] == 'D' ? ".ide" : ".ipl"))
				ordered.push_back(entries[e]);
	}
	return ordered;
}

static bool
ReadReVCBpcAsset(const ReVCBpcAsset &asset, std::vector<unsigned char> &data)
{
	return ExtractReVCBpcEntry(asset.entry, data, asset.archivePath.c_str(), asset.encrypted);
}

bool
HasReVCBpcModel(const char *name)
{
	if(!name || !name[0]) return false;
	std::string key = NormalizeZipPath(name);
	return revcBpcModels.find(key) != revcBpcModels.end();
}

bool
ReadReVCBpcModel(const char *name, std::vector<unsigned char> &data)
{
	if(!name || !name[0]) return false;
	std::string key = NormalizeZipPath(name);
	std::map<std::string, ReVCBpcAsset>::const_iterator it = revcBpcModels.find(key);
	return it != revcBpcModels.end() && ReadReVCBpcAsset(it->second, data);
}


bool
ReadReVCBpcTextureByName(const char *requestedName, std::vector<unsigned char> &data, std::string &name)
{
	if(!requestedName || !requestedName[0]) return false;
	std::string key = ReVCBpcTextureName(requestedName);
	std::map<std::string, ReVCBpcAsset>::const_iterator it = revcBpcTextureByName.find(key);
	if(it == revcBpcTextureByName.end()) return false;
	name = key;
	return ReadReVCBpcAsset(it->second, data);
}


static void
IndexReVCBpcManifests(const std::string &commonPath, bool commonXor,
                      const std::vector<ReVCZipEntry> &commonEntries)
{
	std::vector<unsigned char> config, texdb;
	for(size_t i=0; i<commonEntries.size(); i++){
		std::string key=NormalizeZipPath(commonEntries[i].name);
		if(key=="data/config.dat") ExtractReVCBpcEntry(commonEntries[i], config, commonPath.c_str(), commonXor);
		else if(key=="data/texdb.dat") ExtractReVCBpcEntry(commonEntries[i], texdb, commonPath.c_str(), commonXor);
	}
	std::vector<std::string> archivePaths=ReadReVCManifestEntries(config,"CDIMAGE");
	for(size_t i=0; i<archivePaths.size(); i++){
		std::string path=FindReVCBpcPath(archivePaths[i], false);
		if(path.empty()) continue;
		std::vector<ReVCZipEntry> entries;
		bool encrypted=false;
		if(ReadReVCBpcArchive(entries, path.c_str(), true, &encrypted))
			IndexReVCBpcAssets(path, encrypted, entries);
	}
	std::vector<std::string> texturePaths=ReadReVCManifestEntries(texdb,"TEXDB");
	for(size_t i=0; i<texturePaths.size(); i++){
		std::string path=FindReVCBpcPath(texturePaths[i], true);
		if(path.empty()) continue;
		std::vector<ReVCZipEntry> entries;
		bool encrypted=false;
		if(ReadReVCBpcArchive(entries, path.c_str(), true, &encrypted)){
			IndexReVCBpcAssets(path, encrypted, entries);
			std::string tmbPath=FindReVCBpcTmbPath(texturePaths[i]);
			if(!tmbPath.empty()){
				std::vector<ReVCZipEntry> tmbEntries;
				if(ReadReVCBpcArchive(tmbEntries,tmbPath.c_str(),true,nil))
					PairReVCBpcTextureEntries(path,encrypted,entries,tmbEntries);
			}
		}
	}
	IndexReVCBpcAssets(commonPath, commonXor, commonEntries);
}


void
LoadReVCWorld(void)
{
	std::vector<std::string> images;
	std::vector<ReVCZipEntry> zipEntries;
	CollectFilesRecursive("custom/img", ".img", images);
	std::sort(images.begin(), images.end());
	std::vector<std::string> commonBpcCandidates;
	commonBpcCandidates.push_back("common.bpc");
	commonBpcCandidates.push_back("zip/common.bpc");
	commonBpcCandidates.push_back("custom/zip/common.bpc");
	commonBpcCandidates.push_back("custom/common.bpc");
	std::string commonBpcPath;
	for(size_t i = 0; i < commonBpcCandidates.size(); i++){
		FILE *candidate = fopen_ci(commonBpcCandidates[i].c_str(), "rb");
		if(candidate){ fclose(candidate); commonBpcPath = commonBpcCandidates[i]; break; }
	}
	bool commonBpcXor = false;
	bool hasCommonBpc = !commonBpcPath.empty() &&
		ReadReVCBpcArchive(zipEntries, commonBpcPath.c_str(), true, &commonBpcXor);
	if(hasCommonBpc)
		IndexReVCBpcManifests(commonBpcPath, commonBpcXor, zipEntries);

	// reVC mounts every custom IMG before resolving IDE model names. Its base
	// image (MODELS/GTA3.IMG) was mounted by LoadGame already.
	for(size_t i = 0; i < images.size(); i++)
		AddCdImage(images[i].c_str());

	// reVC map definitions are intentionally sourced only from common.bpc.

	std::vector<unsigned char> commonConfig;
	for(size_t i = 0; i < zipEntries.size(); i++)
		if(NormalizeZipPath(zipEntries[i].name) == "data/config.dat")
			ExtractReVCBpcEntry(zipEntries[i], commonConfig, commonBpcPath.c_str(), commonBpcXor);
	std::vector<ReVCZipEntry> ideEntries = OrderReVCWorldEntries(zipEntries, commonConfig, "IDE");
	// Preserve the common.bpc config order, matching the game manifest.
	for(size_t i = 0; i < ideEntries.size(); i++){
		if(!HasExtension(ideEntries[i].name, ".ide")) continue;
		std::vector<unsigned char> data;
		if(!ExtractReVCBpcEntry(ideEntries[i], data, commonBpcPath.c_str(), commonBpcXor)){
			log("reVC: failed to read common.bpc entry %s\n", ideEntries[i].name.c_str());
			continue;
		}
		std::string virtualPath = "custom/common.bpc::" + ideEntries[i].name;
		currentFile = NewGameFile(const_cast<char*>(virtualPath.c_str()));
		LoadObjectTypesFromBuffer(virtualPath.c_str(), data.data(), data.size());
		log("reVC: finished IDE %s\n", ideEntries[i].name.c_str());
	}

	// reVC has no DEFAULT.DAT/GTA_VC.DAT to trigger the old first-IPL setup.
	// Resolve IMG directories and collisions explicitly, before placements.
	InitCdImages();
	LoadAllCollisions();
	std::vector<ReVCZipEntry> iplEntries = OrderReVCWorldEntries(zipEntries, commonConfig, "IPL");
	for(size_t i = 0; i < iplEntries.size(); i++){
		if(!HasExtension(iplEntries[i].name, ".ipl")) continue;
		std::vector<unsigned char> data;
		if(!ExtractReVCBpcEntry(iplEntries[i], data, commonBpcPath.c_str(), commonBpcXor)){
			log("reVC: failed to read common.bpc entry %s\n", iplEntries[i].name.c_str());
			continue;
		}
		std::string virtualPath = "ariane\\open_map_common_bpc\\" + iplEntries[i].name;
		currentFile = NewGameFile(const_cast<char*>(virtualPath.c_str()));
		LoadSceneFromBuffer(virtualPath.c_str(), data.data(), data.size());
	}

	unsigned worldFiles = 0;
	for(size_t i = 0; i < zipEntries.size(); i++)
		if(HasExtension(zipEntries[i].name, ".ide") || HasExtension(zipEntries[i].name, ".ipl")) worldFiles++;
	log("reVC: loaded %u custom IMG(s), %u common.bpc IDE/IPL file(s) from %s (xor=%d)\n",
	    (unsigned)images.size(), worldFiles,
	    commonBpcPath.empty() ? "(not found)" : commonBpcPath.c_str(), commonBpcXor ? 1 : 0);
	if(!hasCommonBpc)
		log("reVC: common.bpc missing or invalid; no external IDE/IPL sources were used\n");
}


void
LoadLevel(const char *filename)
{
	FILE *file;
	char *line;
	char path[256];
	rw::TexDictionary *curTxd;


	if(file = fopen_ci(filename, "rb"), file == nil)
		return;

	curTxd = rw::TexDictionary::getCurrent();
	while(line = LoadLine(file)){
		if(line[0] == '#')
			continue;
		if(strncmp(line, "EXIT", 4) == 0)
			break;
		else if(strncmp(line, "IMAGEPATH", 9) == 0){
			strcpy(path, line+10);
			strcat(path, "/");
			rw::Image::setSearchPath(path);
		}else if(strncmp(line, "TEXDICTION", 10) == 0){
			rw::TexDictionary *txd;
			txd = LoadTexDictionary(line+11);
			AddTexDictionaries(curTxd, txd);
			txd->destroy();
		}else if(strncmp(line, "COLFILE", 7) == 0){
//			eLevelName currlevel = CGame::currLevel;
//			sscanf(line+8, "%d", (int*)&CGame::currLevel);
			strncpy(path, line+10, 256);
			currentFile = NewGameFile(path);
			LoadCollisionFile(path);
//			CGame::currLevel = currlevel;
		}else if(strncmp(line, "MODELFILE", 9) == 0){
			// TODO
//			CFileLoader::LoadModelFile(line+10);
//			debug("MODELFILE\n");
		}else if(strncmp(line, "HIERFILE", 8) == 0){
			// TODO
//			CFileLoader::LoadClumpFile(line+9);
//			debug("HIERFILE\n");
		}else if(strncmp(line, "IDE", 3) == 0){
			strncpy(path, line+4, 256);
			currentFile = NewGameFile(path);
			LoadObjectTypes(path);
		}else if(strncmp(line, "IPL", 3) == 0){
			if(!haveFinishedDefinitions){
							InitCdImages();
				LoadAllCollisions();
				haveFinishedDefinitions = true;
			}

			strncpy(path, line+4, 256);
			currentFile = NewGameFile(path);
			LoadScene(path);
		}else if(strncmp(line, "MAPZONE", 7) == 0){
//			debug("MAPZONE\n");
			strncpy(path, line+8, 256);
			currentFile = NewGameFile(path);
			LoadMapZones(path);
		}else if(strncmp(line, "SPLASH", 6) == 0){
//			printf("[SPLASH %s]\n", line+7);
		}else if(strncmp(line, "CDIMAGE", 7) == 0){
			AddCdImage(line+8);
		}else if(strncmp(line, "IMG", 3) == 0){
			AddCdImage(line+4);
		}
	}
	fclose(file);
}

static void rememberBinaryImage(int32 *images, int *numImages, int32 imageIndex);
static bool SaveBinaryImageByIndex(int32 imgIdx, BinaryIplSaveResult *result, int *numDeleted, int *numMoved);
static void WriteInstLine(FILE *f, ObjectInst *inst, int lodIdx, bool deleted);
static bool BuildBinaryImageByIndex(int32 imgIdx, BinaryIplSaveResult *result, int *numDeleted, int *numMoved,
                                    std::vector<uint8> *outBuffer,
                                    std::vector<std::pair<ObjectInst*, int>> *rebuiltIndexUpdates);
static bool BuildBinaryStandaloneImageByIndex(int32 imgIdx, BinaryIplSaveResult *result, int *numDeleted, int *numMoved,
                                              std::vector<uint8> *outBuffer,
                                              std::vector<std::pair<ObjectInst*, int>> *rebuiltIndexUpdates);

static int
CollectRelatedStreamingImages(const char *path, int32 *images, int maxImages)
{
	const char *filename, *ext, *s;
	char *t, scenename[256];
	int len;
	int numImages = 0;

	if(path == nil || !isSA())
		return 0;

	filename = strrchr(path, '\\');
	if(filename == nil)
		filename = strrchr(path, '/');
	if(filename == nil)
		filename = path - 1;
	ext = strchr(filename+1, '.');
	if(ext == nil)
		return 0;

	t = scenename;
	for(s = filename+1; s != ext && (t - scenename) < (int)sizeof(scenename)-8; s++)
		*t++ = *s;
	*t = '\0';
	strcat(scenename, "_stream");
	len = strlen(scenename);

	for(int i = 0; i < NUMIPLS; i++){
		IplDef *ipl = GetIplDef(i);
		if(ipl == nil || ipl->imageIndex < 0)
			continue;
		if(rw::strncmp_ci(scenename, ipl->name, len) != 0)
			continue;
		if(numImages < maxImages)
			rememberBinaryImage(images, &numImages, ipl->imageIndex);
	}
	return numImages;
}

static bool
IsImageInList(int32 imageIndex, int32 *images, int numImages)
{
	for(int i = 0; i < numImages; i++)
		if(images[i] == imageIndex)
			return true;
	return false;
}

static bool
ResolveSceneReadPath(const char *filename, char *realpath, size_t realpathSize)
{
	CPtrNode *p;
	const char *srcPath = nil;

	if(gSaveDestination == SAVE_DESTINATION_MODLOADER){
		srcPath = ModloaderGetSourcePath(filename);
		if(srcPath){
			strncpy(realpath, srcPath, realpathSize);
			realpath[realpathSize-1] = '\0';
		}else{
			strncpy(realpath, filename, realpathSize);
			realpath[realpathSize-1] = '\0';
			rw::makePath(realpath);
		}
		return true;
	}

	for(p = instances.first; p; p = p->next){
		ObjectInst *inst = (ObjectInst*)p->item;
		if(inst->m_file == nil)
			continue;
		if(LogicalPathEquals(inst->m_file->name, filename)){
			srcPath = inst->m_file->sourcePath;
			break;
		}
	}

	if(srcPath){
		strncpy(realpath, srcPath, realpathSize);
		realpath[realpathSize-1] = '\0';
	}else{
		strncpy(realpath, filename, realpathSize);
		realpath[realpathSize-1] = '\0';
		rw::makePath(realpath);
	}
	return true;
}

static bool
EnsureParentDirectories(const char *path)
{
	if(path == nil || path[0] == '\0')
		return false;

	char dirpath[1024];
	strncpy(dirpath, path, sizeof(dirpath)-1);
	dirpath[sizeof(dirpath)-1] = '\0';
	char *slash = strrchr(dirpath, '/');
#ifdef _WIN32
	char *backslash = strrchr(dirpath, '\\');
	if(backslash && (slash == nil || backslash > slash))
		slash = backslash;
#endif
	if(slash == nil)
		return true;
	*slash = '\0';
	if(dirpath[0] == '\0')
		return true;

	for(char *p = dirpath; *p; p++){
		if(*p != '/' && *p != '\\')
			continue;
		char saved = *p;
		*p = '\0';
		if(dirpath[0] != '\0'){
#ifdef _WIN32
			_mkdir(dirpath);
#else
			mkdir(dirpath, 0777);
#endif
		}
		*p = saved;
	}
#ifdef _WIN32
	_mkdir(dirpath);
#else
	mkdir(dirpath, 0777);
#endif
	return true;
}

static bool
ReplacePath(const char *src, const char *dst)
{
#ifdef _WIN32
	return MoveFileExA(src, dst, MOVEFILE_REPLACE_EXISTING | MOVEFILE_COPY_ALLOWED | MOVEFILE_WRITE_THROUGH) != 0;
#else
	return rename(src, dst) == 0;
#endif
}

struct PendingSaveFile
{
	std::string finalPath;
	std::vector<uint8> data;
	std::string tempPath;
	std::string backupPath;
	bool hadOriginal = false;
	bool backupMoved = false;
	bool committed = false;
};

static bool
IsDefaultCustomIplLogicalPath(const char *path)
{
	return LogicalPathEquals(path, "data/maps/custom.ipl");
}

static bool
LineExistsTrimmed(const std::string &text, const char *line)
{
	const char *start = text.c_str();
	const char *end = start + text.size();
	size_t lineLen = strlen(line);

	while(start < end){
		const char *lineStart = start;
		const char *lineEnd = start;
		while(lineEnd < end && *lineEnd != '\n' && *lineEnd != '\r')
			lineEnd++;
		const char *nextLine = lineEnd;
		while(lineStart < lineEnd && isspace((unsigned char)*lineStart))
			lineStart++;
		while(lineEnd > lineStart && isspace((unsigned char)*(lineEnd-1)))
			lineEnd--;
		if((size_t)(lineEnd - lineStart) == lineLen &&
		   strncmp(lineStart, line, lineLen) == 0)
			return true;
		while(nextLine < end && (*nextLine == '\n' || *nextLine == '\r'))
			nextLine++;
		start = nextLine;
	}
	return false;
}

static const char*
GetMainDatLogicalPath(void)
{
	switch(gameversion){
	case GAME_III: return "data/gta3.dat";
	case GAME_VC:  return "data/gta_vc.dat";
	case GAME_SA:  return "data/gta.dat";
	case GAME_LCS: return "data/gta_lcs.dat";
	case GAME_VCS: return "data/gta_vcs.dat";
	default:       return nil;
	}
}

static bool
DatContainsIplEntry(const std::string &text, const char *iplPath)
{
	const char *line = text.c_str();
	const char *textEnd = line + text.size();
	while(line < textEnd){
		const char *lineEnd = line;
		while(lineEnd < textEnd && *lineEnd != '\n' && *lineEnd != '\r')
			lineEnd++;
		const char *nextLine = lineEnd;

		const char *entry = line;
		while(entry < lineEnd && isspace((unsigned char)*entry))
			entry++;
		if(lineEnd - entry >= 4 &&
		   rw::strncmp_ci(entry, "IPL", 3) == 0 &&
		   isspace((unsigned char)entry[3])){
			entry += 3;
			while(entry < lineEnd && isspace((unsigned char)*entry))
				entry++;
			while(lineEnd > entry && isspace((unsigned char)*(lineEnd-1)))
				lineEnd--;

			std::string existingPath(entry, lineEnd);
			if(LogicalPathEquals(existingPath.c_str(), iplPath))
				return true;
		}

		while(nextLine < textEnd && (*nextLine == '\n' || *nextLine == '\r'))
			nextLine++;
		line = nextLine;
	}
	return false;
}

static bool
QueueOriginalCustomIplDatSave(std::vector<PendingSaveFile> &pendingFiles)
{
	const char *datLogicalPath = GetMainDatLogicalPath();
	if(datLogicalPath == nil)
		return false;

	char datPath[1024];
	const char *sourcePath = ModloaderGetSourcePath(datLogicalPath);
	if(sourcePath){
		strncpy(datPath, sourcePath, sizeof(datPath)-1);
		datPath[sizeof(datPath)-1] = '\0';
	}else{
		strncpy(datPath, datLogicalPath, sizeof(datPath)-1);
		datPath[sizeof(datPath)-1] = '\0';
		rw::makePath(datPath);
	}

	FILE *f = fopen(datPath, "rb");
	if(f == nil){
		log("SaveScene: can't read %s before registering custom IPL\n", datPath);
		return false;
	}
	std::string out;
	char buf[1024];
	size_t n;
	while((n = fread(buf, 1, sizeof(buf), f)) > 0)
		out.append(buf, n);
	bool readOk = ferror(f) == 0;
	fclose(f);
	if(!readOk){
		log("SaveScene: failed reading %s before registering custom IPL\n", datPath);
		return false;
	}

	// Keep the native DAT spelling used by the games; comparisons accept
	// either slash style so an existing equivalent entry is not duplicated.
	const char *iplPath = "data\\maps\\custom.ipl";
	if(DatContainsIplEntry(out, iplPath))
		return true;
	if(!out.empty() && out[out.size()-1] != '\n' && out[out.size()-1] != '\r')
		out += "\n";
	out += "IPL ";
	out += iplPath;
	out += "\n";

	PendingSaveFile pending;
	pending.finalPath = datPath;
	pending.data.assign(out.begin(), out.end());
	pendingFiles.push_back(pending);
	return true;
}

static bool
QueueModloaderCustomIplManifestSave(std::vector<PendingSaveFile> &pendingFiles)
{
	const char *manifestLogicalPath = "ariane_custom.txt";
	const char *manifestLine = "IPL data/maps/custom.ipl";
	char manifestPath[1024];

	if(!BuildModloaderLogicalExportPath(manifestLogicalPath, manifestPath, sizeof(manifestPath)))
		return false;

	std::string out;
	FILE *f = fopen(manifestPath, "rb");
	if(f){
		char buf[1024];
		size_t n;
		while((n = fread(buf, 1, sizeof(buf), f)) > 0)
			out.append(buf, n);
		fclose(f);
	}
	if(!LineExistsTrimmed(out, manifestLine)){
		if(!out.empty() && out[out.size()-1] != '\n' && out[out.size()-1] != '\r')
			out += "\n";
		out += manifestLine;
		out += "\n";
	}

	for(size_t i = 0; i < pendingFiles.size(); i++){
		if(pendingFiles[i].finalPath == manifestPath){
			pendingFiles[i].data.assign(out.begin(), out.end());
			return true;
		}
	}

	PendingSaveFile pending;
	pending.finalPath = manifestPath;
	pending.data.assign(out.begin(), out.end());
	pendingFiles.push_back(pending);
	return true;
}

static bool
CommitPendingSaveFiles(std::vector<PendingSaveFile> &files)
{
	for(size_t i = 0; i < files.size(); i++){
		PendingSaveFile &file = files[i];
		if(!EnsureParentDirectories(file.finalPath.c_str())){
			log("SaveScene: failed to create parent directories for %s\n", file.finalPath.c_str());
			return false;
		}
		file.tempPath = file.finalPath + ".ariane.tmp";
		file.backupPath = file.finalPath + ".ariane.bak";
		remove(file.tempPath.c_str());
		remove(file.backupPath.c_str());

		FILE *f = fopen(file.tempPath.c_str(), "wb");
		if(f == nil){
			log("SaveScene: can't create temp file %s\n", file.tempPath.c_str());
			goto fail;
		}
		if(!file.data.empty()){
			size_t written = fwrite(&file.data[0], 1, file.data.size(), f);
			fclose(f);
			if(written != file.data.size()){
				log("SaveScene: short write for temp file %s\n", file.tempPath.c_str());
				goto fail;
			}
		}else
			fclose(f);
	}

	for(size_t i = 0; i < files.size(); i++){
		PendingSaveFile &file = files[i];
		FILE *existing = fopen(file.finalPath.c_str(), "rb");
		if(existing){
			fclose(existing);
			file.hadOriginal = true;
			if(!ReplacePath(file.finalPath.c_str(), file.backupPath.c_str())){
				log("SaveScene: can't move %s to backup %s\n",
				    file.finalPath.c_str(), file.backupPath.c_str());
				goto fail;
			}
			file.backupMoved = true;
		}
	}

	for(size_t i = 0; i < files.size(); i++){
		PendingSaveFile &file = files[i];
		if(!ReplacePath(file.tempPath.c_str(), file.finalPath.c_str())){
			log("SaveScene: can't promote temp file %s to %s\n",
			    file.tempPath.c_str(), file.finalPath.c_str());
			goto fail;
		}
		file.committed = true;
	}

	for(size_t i = 0; i < files.size(); i++)
		if(files[i].backupMoved)
			remove(files[i].backupPath.c_str());
	return true;

fail:
	for(size_t i = 0; i < files.size(); i++){
		PendingSaveFile &file = files[i];
		if(file.committed)
			remove(file.finalPath.c_str());
		if(file.backupMoved){
			ReplacePath(file.backupPath.c_str(), file.finalPath.c_str());
			file.backupMoved = false;
		}
		remove(file.tempPath.c_str());
		remove(file.backupPath.c_str());
	}
	return false;
}

static int
FormatInstLine(char *dst, size_t size, ObjectInst *inst, int lodIdx, bool deleted)
{
	ObjectDef *obj = GetObjectDef(inst->m_objectId);

	int area = inst->m_area;
	if(isSA()){
		if(inst->m_isUnimportant) area |= 0x100;
		if(inst->m_isUnderWater) area |= 0x400;
		if(inst->m_isTunnel) area |= 0x800;
		if(inst->m_isTunnelTransition) area |= 0x1000;
	}

	const char *prefix = deleted ? "# " : "";
	if(isSA()){
		return snprintf(dst, size, "%s%d, %s, %d, %f, %f, %f, %f, %f, %f, %f, %d\n",
			prefix,
			inst->m_objectId, obj->m_name, area,
			inst->m_translation.x, inst->m_translation.y, inst->m_translation.z,
			inst->m_rotation.x, inst->m_rotation.y, inst->m_rotation.z, inst->m_rotation.w,
			lodIdx);
	}
	if(isVC()){
		return snprintf(dst, size, "%s%d, %s, %d, %f, %f, %f, 1, 1, 1, %f, %f, %f, %f\n",
			prefix,
			inst->m_objectId, obj->m_name, area,
			inst->m_translation.x, inst->m_translation.y, inst->m_translation.z,
			inst->m_rotation.x, inst->m_rotation.y, inst->m_rotation.z, inst->m_rotation.w);
	}
	return snprintf(dst, size, "%s%d, %s, %f, %f, %f, 1, 1, 1, %f, %f, %f, %f\n",
		prefix,
		inst->m_objectId, obj->m_name,
		inst->m_translation.x, inst->m_translation.y, inst->m_translation.z,
		inst->m_rotation.x, inst->m_rotation.y, inst->m_rotation.z, inst->m_rotation.w);
}

static void
AppendInstLine(std::string &out, ObjectInst *inst, int lodIdx, bool deleted)
{
	char linebuf[512];
	int written = FormatInstLine(linebuf, sizeof(linebuf), inst, lodIdx, deleted);
	if(written > 0)
		out.append(linebuf, (size_t)written);
}

struct TextLodIndexState
{
	std::vector<std::pair<ObjectInst*, int>> instOutputIndices;
	std::vector<int> oldOutputIndices;
};

static int
FindTextOutputIndexForInst(const TextLodIndexState &state, ObjectInst *inst)
{
	for(size_t i = 0; i < state.instOutputIndices.size(); i++)
		if(state.instOutputIndices[i].first == inst)
			return state.instOutputIndices[i].second;
	return -1;
}

static int
FindAssociatedTextLodOutputIndex(ObjectInst *inst, const TextLodIndexState &state)
{
	if(inst == nil || !isSA())
		return -1;

	int lodObjId = GetLodForObject(inst->m_objectId);
	if(lodObjId < 0 || lodObjId == inst->m_objectId)
		return -1;

	int bestIndex = -1;
	float bestDistSq = 1.0e30f;
	for(size_t i = 0; i < state.instOutputIndices.size(); i++){
		ObjectInst *other = state.instOutputIndices[i].first;
		if(other == nil || other == inst || other->m_isDeleted)
			continue;
		if(other->m_objectId != lodObjId)
			continue;

		float dx = inst->m_translation.x - other->m_translation.x;
		float dy = inst->m_translation.y - other->m_translation.y;
		float dz = inst->m_translation.z - other->m_translation.z;
		float distSq = dx*dx + dy*dy + dz*dz;
		if(distSq < bestDistSq){
			bestDistSq = distSq;
			bestIndex = state.instOutputIndices[i].second;
		}
	}

	if(bestIndex >= 0 && bestDistSq <= sq(250.0f))
		return bestIndex;
	return -1;
}

static void
BuildTextLodIndexState(ObjectInst **insts, int numInsts, TextLodIndexState &state)
{
	int maxOldIndex = -1;
	int outputIndex = 0;

	state.instOutputIndices.clear();
	state.oldOutputIndices.clear();

	for(int i = 0; i < numInsts; i++)
		if(insts[i] && insts[i]->m_iplIndex > maxOldIndex)
			maxOldIndex = insts[i]->m_iplIndex;
	if(maxOldIndex >= 0)
		state.oldOutputIndices.assign(maxOldIndex + 1, -1);

	for(int i = 0; i < numInsts; i++){
		ObjectInst *inst = insts[i];
		if(inst == nil)
			continue;
		if(inst->m_isDeleted){
			// Text saves retain this line as a comment for undo/history, but
			// GTA ignores comments when assigning text IPL instance ordinals.
			continue;
		}

		state.instOutputIndices.push_back(std::make_pair(inst, outputIndex));
		if(inst->m_iplIndex >= 0 && inst->m_iplIndex < (int)state.oldOutputIndices.size())
			state.oldOutputIndices[inst->m_iplIndex] = outputIndex;
		outputIndex++;
	}
}

static int
ResolveTextOutputLodIndex(ObjectInst *inst, const TextLodIndexState &state)
{
	if(inst == nil || inst->m_isDeleted)
		return inst ? inst->m_lodId : -1;

	int selfIndex = FindTextOutputIndexForInst(state, inst);

	if(inst->m_lod && !inst->m_lod->m_isDeleted){
		int idx = FindTextOutputIndexForInst(state, inst->m_lod);
		if(idx >= 0)
			return idx;
	}

	if(inst->m_lodId >= 0 && inst->m_lodId < (int)state.oldOutputIndices.size()){
		int idx = state.oldOutputIndices[inst->m_lodId];
		if(idx >= 0 && idx != selfIndex)
			return idx;
	}

	if(inst->m_lodId >= 0){
		int associatedIdx = FindAssociatedTextLodOutputIndex(inst, state);
		if(associatedIdx >= 0 && associatedIdx != selfIndex)
			return associatedIdx;
	}

	return -1;
}

static bool
BuildSceneFileContents(const char *filename, ObjectInst **insts, int numInsts, bool compactDeletes,
                       std::string &out)
{
	FILE *fin;
	ObjectInst *inst;
	char realpath[1024];
	TextLodIndexState lodIndexState;

	out.clear();
	BuildTextLodIndexState(insts, numInsts, lodIndexState);
	ResolveSceneReadPath(filename, realpath, sizeof(realpath));
	fin = fopen(realpath, "rb");
	if(fin){
		char linebuf[1024];
		bool inInstSection = false;
		bool instWritten = false;

		auto isSectionLine = [](const char *line, const char *section) {
			while(*line && isspace((unsigned char)*line))
				line++;
			size_t sectionLen = strlen(section);
			if(strncmp(line, section, sectionLen) != 0)
				return false;
			line += sectionLen;
			while(*line && isspace((unsigned char)*line))
				line++;
			return *line == '\0' || *line == '#' ||
			       (line[0] == '/' && line[1] == '/');
		};

		while(fgets(linebuf, sizeof(linebuf), fin)){
			char *s = linebuf;
			while(*s && isspace((unsigned char)*s)) s++;

			if(!inInstSection){
				if(isSectionLine(s, "inst")){
					inInstSection = true;
					out += "inst\n";
					for(int i = 0; i < numInsts; i++){
						inst = insts[i];
						if(compactDeletes && inst->m_isDeleted)
							continue;
						AppendInstLine(out, inst, ResolveTextOutputLodIndex(inst, lodIndexState),
						               !compactDeletes && inst->m_isDeleted);
					}
					instWritten = true;
				}else
					out += linebuf;
			}else{
				if(isSectionLine(s, "end")){
					out += "end\n";
					inInstSection = false;
				}
			}
		}
		fclose(fin);

		if(!instWritten){
			out += "inst\n";
			for(int i = 0; i < numInsts; i++){
				inst = insts[i];
				if(compactDeletes && inst->m_isDeleted)
					continue;
				AppendInstLine(out, inst, ResolveTextOutputLodIndex(inst, lodIndexState),
				               !compactDeletes && inst->m_isDeleted);
			}
			out += "end\n";
		}
	}else{
		out += "inst\n";
		for(int i = 0; i < numInsts; i++){
			inst = insts[i];
			if(compactDeletes && inst->m_isDeleted)
				continue;
			AppendInstLine(out, inst, ResolveTextOutputLodIndex(inst, lodIndexState),
			               !compactDeletes && inst->m_isDeleted);
		}
		out += "end\n";
	}
	return true;
}

static bool
WriteSceneFileInternal(const char *filename, ObjectInst **insts, int numInsts, bool compactDeletes)
{
	std::string out;
	char realpath[1024];
	if(!BuildSceneFileContents(filename, insts, numInsts, compactDeletes, out))
		return false;
	ResolveSceneReadPath(filename, realpath, sizeof(realpath));
	if(!EnsureParentDirectories(realpath))
		return false;

	std::vector<PendingSaveFile> files;
	PendingSaveFile sceneFile;
	sceneFile.finalPath = realpath;
	sceneFile.data.assign(out.begin(), out.end());
	files.push_back(sceneFile);
	if(IsDefaultCustomIplLogicalPath(filename) &&
	   !QueueOriginalCustomIplDatSave(files))
		return false;
	return CommitPendingSaveFiles(files);
}


// Write one instance line to file
static void
WriteInstLine(FILE *f, ObjectInst *inst, int lodIdx, bool deleted)
{
	char linebuf[512];
	int written = FormatInstLine(linebuf, sizeof(linebuf), inst, lodIdx, deleted);
	if(written > 0)
		fwrite(linebuf, 1, (size_t)written, f);
}

static bool
QueueSceneFileSave(const char *filename, ObjectInst **insts, int numInsts, bool compactDeletes,
                   std::vector<PendingSaveFile> &pendingFiles)
{
	std::string out;
	char exportPath[1024];
	if(!BuildSceneFileContents(filename, insts, numInsts, compactDeletes, out))
		return false;
	if(!BuildModloaderLogicalExportPath(filename, exportPath, sizeof(exportPath)))
		return false;

	PendingSaveFile pending;
	pending.finalPath = exportPath;
	pending.data.assign(out.begin(), out.end());
	pendingFiles.push_back(pending);
	if(gSaveDestination == SAVE_DESTINATION_MODLOADER &&
	   IsDefaultCustomIplLogicalPath(filename) &&
	   !QueueModloaderCustomIplManifestSave(pendingFiles))
		return false;
	return true;
}

static std::vector<ObjectInst*>
CollectProjectedOrphanLods(const char *filename,
                          const std::vector<ObjectInst*> &oldTextInsts,
                          int32 *relatedImages, int numRelatedImages)
{
	const int numTextInsts = (int)oldTextInsts.size();
	std::vector<int> liveChildren(numTextInsts, 0);
	std::vector<int> deletedChildren(numTextInsts, 0);
	std::vector<int> textIndexCounts(numTextInsts, 0);
	std::vector<bool> projected(numTextInsts, false);
	std::vector<ObjectInst*> projectedLods;

	// The IPL lod index is authoritative. Keep this pass pure: save and backup
	// both use its result, and neither may leave pointer repairs behind on error.
	for(CPtrNode *p = instances.first; p; p = p->next){
		ObjectInst *textInst = (ObjectInst*)p->item;
		if(textInst && textInst->m_imageIndex < 0 && textInst->m_file &&
		   LogicalPathEquals(textInst->m_file->name, filename) &&
		   textInst->m_iplIndex >= 0 && textInst->m_iplIndex < numTextInsts)
			textIndexCounts[textInst->m_iplIndex]++;
	}

	for(CPtrNode *p = instances.first; p; p = p->next){
		ObjectInst *child = (ObjectInst*)p->item;
		if(child == nil || child->m_lodId < 0 || child->m_lodId >= numTextInsts)
			continue;
		if(textIndexCounts[child->m_lodId] != 1)
			continue;

		bool belongsToFamily =
			(child->m_imageIndex < 0 && child->m_file &&
			 LogicalPathEquals(child->m_file->name, filename)) ||
			(child->m_imageIndex >= 0 &&
			 IsImageInList(child->m_imageIndex, relatedImages, numRelatedImages));
		if(!belongsToFamily)
			continue;

		ObjectInst *lod = oldTextInsts[child->m_lodId];
		if(lod == nil || lod == child)
			continue;
		if(child->m_isDeleted)
			deletedChildren[child->m_lodId]++;
		else
			liveChildren[child->m_lodId]++;
	}

	// Closing transitively matters for HD -> LOD -> super-LOD chains. Projecting
	// one LOD changes it from a live child into a deleted child of its own LOD.
	bool changed;
	do{
		changed = false;
		for(int i = 0; i < numTextInsts; i++){
			ObjectInst *lod = oldTextInsts[i];
			if(projected[i] || textIndexCounts[i] != 1 ||
			   lod == nil || lod->m_isDeleted ||
			   liveChildren[i] != 0 || deletedChildren[i] == 0)
				continue;

			projected[i] = true;
			projectedLods.push_back(lod);
			changed = true;

			int parentIndex = lod->m_lodId;
			if(parentIndex >= 0 && parentIndex < numTextInsts &&
			   textIndexCounts[parentIndex] == 1 &&
			   oldTextInsts[parentIndex] && oldTextInsts[parentIndex] != lod){
				if(liveChildren[parentIndex] > 0)
					liveChildren[parentIndex]--;
				deletedChildren[parentIndex]++;
			}
		}
	}while(changed);

	return projectedLods;
}

class ScopedLodDeletionProjection
{
public:
	explicit ScopedLodDeletionProjection(const std::vector<ObjectInst*> &projected)
	: m_projected(projected), m_restore(true)
	{
		for(size_t i = 0; i < m_projected.size(); i++)
			m_projected[i]->m_isDeleted = true;
	}

	~ScopedLodDeletionProjection()
	{
		if(m_restore)
			for(size_t i = 0; i < m_projected.size(); i++)
				m_projected[i]->m_isDeleted = false;
	}

	void Commit()
	{
		for(size_t i = 0; i < m_projected.size(); i++){
			StampChangeSeq(m_projected[i]);
			m_projected[i]->Deselect();
		}
		m_restore = false;
	}

private:
	std::vector<ObjectInst*> m_projected;
	bool m_restore;

	ScopedLodDeletionProjection(const ScopedLodDeletionProjection&);
	ScopedLodDeletionProjection &operator=(const ScopedLodDeletionProjection&);
};

// Save all instances that belong to a given IPL file
// Text-only IPLs keep the historical "commented delete" behaviour.
// For SA families with related streaming IPLs, the text file is compacted
// and all related binary LOD indices are remapped before save.
BinaryIplSaveResult
SaveScene(const char *filename)
{
	CPtrNode *p;
	ObjectInst *inst;
	BinaryIplSaveResult result = {};

	// Collect all instances belonging to this file
	int numInsts = 0;
	ObjectInst *fileInsts[8096];
	for(p = instances.first; p; p = p->next){
		inst = (ObjectInst*)p->item;
		if(LogicalPathEquals(inst->m_file->name, filename))
			fileInsts[numInsts++] = inst;
	}

	int32 relatedImages[256];
	int numRelatedImages = CollectRelatedStreamingImages(filename, relatedImages, 256);

	if(numInsts == 0 && numRelatedImages == 0){
		log("SaveScene: no instances found for %s\n", filename);
		return result;
	}

	// Sort by original m_iplIndex
	for(int i = 0; i < numInsts - 1; i++)
		for(int j = i + 1; j < numInsts; j++)
			if(fileInsts[i]->m_iplIndex > fileInsts[j]->m_iplIndex){
				ObjectInst *tmp = fileInsts[i];
				fileInsts[i] = fileInsts[j];
				fileInsts[j] = tmp;
			}

	if(numRelatedImages > 0){
		log("SaveScene: family save begin for %s with %d related streaming IPL(s)\n",
			filename, numRelatedImages);
		hotReloadTrace("SaveScene: family save begin for %s with %d related streaming IPL(s)\n",
			filename, numRelatedImages);
		struct SavedTextState
		{
			ObjectInst *inst;
			int oldIplIndex;
			int oldLodId;
			ObjectInst *oldLod;
		};
		struct SavedBinaryState
		{
			ObjectInst *inst;
			int oldLodId;
			ObjectInst *oldLod;
			bool oldDirty;
			int oldBinInstIndex;
		};

		int maxOldIndex = -1;
		for(int i = 0; i < numInsts; i++)
			if(fileInsts[i]->m_iplIndex > maxOldIndex)
				maxOldIndex = fileInsts[i]->m_iplIndex;

		std::vector<int> oldToNew(maxOldIndex+1, -1);
		std::vector<ObjectInst*> oldTextInsts(maxOldIndex+1, nil);
		std::vector<SavedTextState> textStates;
		std::vector<SavedBinaryState> binaryStates;

		ObjectInst *activeTextInsts[8096];
		int numActiveTextInsts = 0;

		for(int i = 0; i < numInsts; i++){
			inst = fileInsts[i];
			textStates.push_back({ inst, inst->m_iplIndex, inst->m_lodId, inst->m_lod });
			if(inst->m_iplIndex >= 0 && inst->m_iplIndex <= maxOldIndex)
				oldTextInsts[inst->m_iplIndex] = inst;
		}

		std::vector<ObjectInst*> projectedOrphanLods =
			CollectProjectedOrphanLods(filename, oldTextInsts, relatedImages, numRelatedImages);
		ScopedLodDeletionProjection orphanProjection(projectedOrphanLods);
		for(size_t i = 0; i < projectedOrphanLods.size(); i++){
			ObjectInst *lod = projectedOrphanLods[i];
			log("SaveScene: projecting orphaned LOD %d (model %d) after child deletion\n",
			    lod->m_iplIndex, lod->m_objectId);
			hotReloadTrace("SaveScene: projecting orphaned LOD %d (model %d) after child deletion\n",
			               lod->m_iplIndex, lod->m_objectId);
		}

		for(int i = 0; i < numInsts; i++){
			inst = fileInsts[i];
			if(inst->m_isDeleted)
				continue;
			oldToNew[inst->m_iplIndex] = numActiveTextInsts;
			activeTextInsts[numActiveTextInsts++] = inst;
		}

		for(int i = 0; i < numActiveTextInsts; i++){
			inst = activeTextInsts[i];

			int oldLodId = inst->m_lodId;
			if(oldLodId >= 0 &&
			   oldLodId <= maxOldIndex &&
			   oldTextInsts[oldLodId] &&
			   !oldTextInsts[oldLodId]->m_isDeleted){
				inst->m_lod = oldTextInsts[oldLodId];
				inst->m_lodId = oldToNew[oldLodId];
			}else{
				inst->m_lod = nil;
				inst->m_lodId = -1;
			}
		}

		for(p = instances.first; p; p = p->next){
			inst = (ObjectInst*)p->item;
			if(inst->m_imageIndex < 0)
				continue;
			if(!IsImageInList(inst->m_imageIndex, relatedImages, numRelatedImages))
				continue;

			binaryStates.push_back({ inst, inst->m_lodId, inst->m_lod, inst->m_isDirty, inst->m_binInstIndex });

			int oldLodId = inst->m_lodId;
			if(oldLodId >= 0 &&
			   oldLodId <= maxOldIndex &&
			   oldTextInsts[oldLodId] &&
			   !oldTextInsts[oldLodId]->m_isDeleted){
				inst->m_lod = oldTextInsts[oldLodId];
				inst->m_lodId = oldToNew[oldLodId];
			}else{
				inst->m_lod = nil;
				inst->m_lodId = -1;
			}

			// Deleted instances are not present in the compacted file. Their logical
			// LOD is restored after the save, but the temporary on-disk remap must
			// not turn them into in-place patch candidates.
			if(!inst->m_isDeleted && inst->m_lodId != oldLodId)
				inst->m_isDirty = true;
		}

		int numDeleted = 0;
		int numMoved = 0;
		bool binarySaveFailed = false;
		std::vector<PendingSaveFile> pendingFiles;
		std::vector<std::pair<ObjectInst*, int>> rebuiltIndexUpdates;
		for(int i = 0; i < numRelatedImages; i++){
			GameFile *relatedFile = GetGameFileFromImage(relatedImages[i]);
			log("SaveScene: patching related image %d (%s) for parent %s\n",
				relatedImages[i] & 0xFFFFFF,
				relatedFile && relatedFile->name ? relatedFile->name : "<unknown>",
				filename);
			hotReloadTrace("SaveScene: patching related image %d (%s) for parent %s\n",
				relatedImages[i] & 0xFFFFFF,
				relatedFile && relatedFile->name ? relatedFile->name : "<unknown>",
				filename);
			if(gSaveDestination == SAVE_DESTINATION_MODLOADER){
				std::vector<uint8> writeBuf;
				std::vector<std::pair<ObjectInst*, int>> imageRebuiltUpdates;
				if(!BuildBinaryStandaloneImageByIndex(relatedImages[i], &result, &numDeleted, &numMoved,
				                                      &writeBuf, &imageRebuiltUpdates)){
					binarySaveFailed = true;
					break;
				}
				if(!writeBuf.empty()){
					char exportPath[1024];
					if(!BuildModloaderImageEntryExportPath(relatedImages[i], exportPath, sizeof(exportPath))){
						binarySaveFailed = true;
						result.numFailedFiles++;
						break;
					}

					PendingSaveFile pending;
					pending.finalPath = exportPath;
					pending.data.swap(writeBuf);
					pendingFiles.push_back(pending);
					rebuiltIndexUpdates.insert(rebuiltIndexUpdates.end(),
					                           imageRebuiltUpdates.begin(), imageRebuiltUpdates.end());
				}
			}else if(!SaveBinaryImageByIndex(relatedImages[i], &result, &numDeleted, &numMoved)){
				binarySaveFailed = true;
				break;
			}
		}

		if(!binarySaveFailed){
			if(gSaveDestination == SAVE_DESTINATION_MODLOADER){
				// A streamed-only family has no text payload to rewrite. In
				// particular, there may be no text ObjectInst from which to recover
				// the selected Mod Loader source path.
				if((numInsts > 0 &&
				    !QueueSceneFileSave(filename, fileInsts, numInsts, true, pendingFiles)) ||
				   !CommitPendingSaveFiles(pendingFiles)){
					binarySaveFailed = true;
					result.numFailedFiles++;
				}else{
					for(size_t i = 0; i < rebuiltIndexUpdates.size(); i++)
						rebuiltIndexUpdates[i].first->m_binInstIndex = rebuiltIndexUpdates[i].second;
					for(int i = 0; i < numRelatedImages; i++){
						bool hadOutput = false;
						for(size_t pi = 0; pi < pendingFiles.size(); pi++){
							char exportPath[1024];
							if(!BuildModloaderImageEntryExportPath(relatedImages[i], exportPath, sizeof(exportPath)))
								continue;
							if(pendingFiles[pi].finalPath == exportPath){
								hadOutput = true;
								break;
							}
						}
						if(hadOutput)
							rememberBinaryImage(result.savedImages, &result.numSavedImages, relatedImages[i]);
					}
					ModloaderInit();
				}
			}else if(numInsts > 0 &&
			         !WriteSceneFileInternal(filename, fileInsts, numInsts, true))
			{
				binarySaveFailed = true;
				result.numFailedFiles++;
			}
		}

		if(binarySaveFailed){
			log("SaveScene: family save failed for %s\n", filename);
			hotReloadTrace("SaveScene: family save failed for %s\n", filename);
			for(size_t i = 0; i < textStates.size(); i++){
				textStates[i].inst->m_iplIndex = textStates[i].oldIplIndex;
				textStates[i].inst->m_lodId = textStates[i].oldLodId;
				textStates[i].inst->m_lod = textStates[i].oldLod;
			}
			for(size_t i = 0; i < binaryStates.size(); i++){
				binaryStates[i].inst->m_lodId = binaryStates[i].oldLodId;
				binaryStates[i].inst->m_lod = binaryStates[i].oldLod;
				binaryStates[i].inst->m_isDirty = binaryStates[i].oldDirty;
				binaryStates[i].inst->m_binInstIndex = binaryStates[i].oldBinInstIndex;
			}
			result.numSavedImages = 0;
			return result;
		}
		orphanProjection.Commit();
		if(!projectedOrphanLods.empty())
			log("SaveScene: repaired %d orphaned LOD(s) in %s\n",
			    (int)projectedOrphanLods.size(), filename);

		log("SaveScene: family save completed for %s\n", filename);
		hotReloadTrace("SaveScene: family save completed for %s\n", filename);

		// The compacted file contains only live text instances. Keep deleted
		// instances after that range with unique indices so Save -> Undo -> Save
		// cannot make restored entries collide with the compacted live indices.
		int nextTextIndex = 0;
		for(int i = 0; i < numActiveTextInsts; i++)
			activeTextInsts[i]->m_iplIndex = nextTextIndex++;
		for(int i = 0; i < numInsts; i++)
			if(fileInsts[i]->m_isDeleted)
				fileInsts[i]->m_iplIndex = nextTextIndex++;

		// Saving needs temporary on-disk LOD indices, but the logical pointer
		// must survive even when both sides of a deleted HD/LOD pair are omitted
		// from the compacted files. Undo relies on that pointer to restore the
		// pair. Rebuild every runtime LOD id from the preserved pointer and the
		// normalized post-save text indices.
		for(size_t i = 0; i < textStates.size(); i++){
			ObjectInst *savedInst = textStates[i].inst;
			ObjectInst *savedLod = textStates[i].oldLod;
			if(savedLod == nil && textStates[i].oldLodId >= 0 &&
			   textStates[i].oldLodId <= maxOldIndex)
				savedLod = oldTextInsts[textStates[i].oldLodId];
			if(savedLod == savedInst)
				savedLod = nil;
			savedInst->m_lod = savedLod;
			savedInst->m_lodId = savedLod ? savedLod->m_iplIndex : -1;
		}
		for(size_t i = 0; i < binaryStates.size(); i++){
			ObjectInst *savedInst = binaryStates[i].inst;
			ObjectInst *savedLod = binaryStates[i].oldLod;
			if(savedLod == nil && binaryStates[i].oldLodId >= 0 &&
			   binaryStates[i].oldLodId <= maxOldIndex)
				savedLod = oldTextInsts[binaryStates[i].oldLodId];
			if(savedLod == savedInst)
				savedLod = nil;
			savedInst->m_lod = savedLod;
			savedInst->m_lodId = savedLod ? savedLod->m_iplIndex : -1;
		}
	}else{
		if(gSaveDestination == SAVE_DESTINATION_MODLOADER){
			std::vector<PendingSaveFile> pendingFiles;
			if(!QueueSceneFileSave(filename, fileInsts, numInsts, false, pendingFiles) ||
			   !CommitPendingSaveFiles(pendingFiles)){
				result.numFailedFiles++;
				return result;
			}
			ModloaderInit();
		}else if(!WriteSceneFileInternal(filename, fileInsts, numInsts, false)){
			result.numFailedFiles++;
			return result;
		}
	}

	int numActive = 0;
	for(int i = 0; i < numInsts; i++)
		if(!fileInsts[i]->m_isDeleted) numActive++;
	log("Saved IPL: %s (%d instances, %d active)\n", filename, numInsts, numActive);
	return result;
}

// Save modified instances in binary streaming IPLs by patching
// directly in the IMG archive (in-place, same file size).
// Pure transform/area edits patch the current slots in-place.
// If the live set changed (delete/restore), rebuild the inst section by
// compacting surviving entries to the front and updating indices/counts.
static bool
binaryInstNeedsSave(ObjectInst *inst)
{
	return inst->m_imageIndex >= 0 &&
		(inst->m_isDeleted != inst->m_wasSavedDeleted ||
		 (!inst->m_isDeleted && inst->m_isDirty));
}

static int
buildBinaryAreaFlags(ObjectInst *inst)
{
	int area = inst->m_area;
	if(inst->m_isUnimportant) area |= 0x100;
	if(inst->m_isUnderWater) area |= 0x400;
	if(inst->m_isTunnel) area |= 0x800;
	if(inst->m_isTunnelTransition) area |= 0x1000;
	return area;
}

static void
fillBinaryInstData(FileObjectInstance *dst, ObjectInst *inst)
{
	dst->position = inst->m_translation;
	dst->rotation = inst->m_rotation;
	dst->objectId = inst->m_objectId;
	dst->area = buildBinaryAreaFlags(inst);
	dst->lod = inst->m_lodId;
}

static void
rememberBinaryImage(int32 *images, int *numImages, int32 imageIndex)
{
	for(int i = 0; i < *numImages; i++)
		if(images[i] == imageIndex)
			return;
	if(*numImages < 256)
		images[(*numImages)++] = imageIndex;
}

static bool
imageIsInList(int32 imageIndex, const int32 *images, int numImages)
{
	for(int i = 0; i < numImages; i++)
		if(images[i] == imageIndex)
			return true;
	return false;
}

struct BinaryIplHeader
{
	uint32 fourcc;
	uint16 numInst;
	uint8 pad06[14];
	uint16 numCarGens;
	uint8 pad16[6];
	uint32 offsetInst;
	uint8 pad20[28];
	uint32 offsetCarGens;
	uint8 pad40[12];
};
static_assert(sizeof(BinaryIplHeader) == 0x4C, "BinaryIplHeader size mismatch");

static bool
BuildBinaryImageByIndexInternal(int32 imgIdx, BinaryIplSaveResult *result, int *numDeleted, int *numMoved,
                                std::vector<uint8> *outBuffer,
                                std::vector<std::pair<ObjectInst*, int>> *rebuiltIndexUpdates,
                                bool allowStandaloneResize)
{
	CPtrNode *p;
	int size;
	GameFile *imageFile = GetGameFileFromImage(imgIdx);
	const char *imageName = imageFile && imageFile->name ? imageFile->name : "<unknown>";
	uint8 *buffer = ReadFileFromImage(imgIdx, &size);
	if(buffer == nil || *(uint32*)buffer != 0x79726E62){
		log("SaveBinaryIpls: image %d (%s) is not a binary IPL\n",
			imgIdx & 0xFFFFFF, imageName);
		hotReloadTrace("SaveBinaryIpls: image %d (%s) is not a binary IPL\n",
			imgIdx & 0xFFFFFF, imageName);
		rememberBinaryImage(result->failedImages, &result->numFailedImages, imgIdx);
		return false;
	}

	std::vector<uint8> writeBuf(buffer, buffer + size);
	BinaryIplHeader *hdr = (BinaryIplHeader*)&writeBuf[0];
	FileObjectInstance *instData = (FileObjectInstance*)(&writeBuf[0] + hdr->offsetInst);

	std::vector<ObjectInst*> imageInsts;
	imageInsts.reserve(128);
	bool rebuild = false;
	for(p = instances.first; p; p = p->next){
		ObjectInst *inst = (ObjectInst*)p->item;
		if(inst->m_imageIndex != imgIdx)
			continue;
		imageInsts.push_back(inst);
		if(inst->m_isDeleted != inst->m_wasSavedDeleted)
			rebuild = true;
	}

	if(imageInsts.empty())
		return true;

	std::sort(imageInsts.begin(), imageInsts.end(),
		[](ObjectInst *a, ObjectInst *b) {
			if(a->m_binInstIndex != b->m_binInstIndex)
				return a->m_binInstIndex < b->m_binInstIndex;
			return a->m_id < b->m_id;
		});

	uint32 nextOffset = (uint32)size;
	if(hdr->offsetCarGens > hdr->offsetInst && hdr->offsetCarGens < nextOffset)
		nextOffset = hdr->offsetCarGens;
	uint32 oldInstBytes = nextOffset > hdr->offsetInst ? nextOffset - hdr->offsetInst : 0;
	uint32 maxInstBytes = oldInstBytes;
	uint32 maxInstCount = maxInstBytes / sizeof(FileObjectInstance);

	bool modified = false;
	std::vector<int> rebuiltIndices;
	if(rebuild){
		int numAlive = 0;
		for(size_t i = 0; i < imageInsts.size(); i++)
			if(!imageInsts[i]->m_isDeleted)
				numAlive++;

		log("SaveBinaryIpls: rebuilding image %d (%s): %d total inst(s), %d alive\n",
			imgIdx & 0xFFFFFF, imageName, (int)imageInsts.size(), numAlive);
		hotReloadTrace("SaveBinaryIpls: rebuilding image %d (%s): %d total inst(s), %d alive\n",
			imgIdx & 0xFFFFFF, imageName, (int)imageInsts.size(), numAlive);

		if(numAlive == 0 && !allowStandaloneResize){
			log("SaveBinaryIpls: refusing to empty binary IPL image %d (%s)\n",
				imgIdx & 0xFFFFFF, imageName);
			hotReloadTrace("SaveBinaryIpls: refusing to empty binary IPL image %d (%s)\n",
				imgIdx & 0xFFFFFF, imageName);
			result->numBlockedEmptyDeletes++;
			return false;
		}
		if((uint32)numAlive > maxInstCount && !allowStandaloneResize){
			log("SaveBinaryIpls: image %d (%s) needs %d inst(s), but only %u fit in section\n",
				imgIdx & 0xFFFFFF, imageName, numAlive, maxInstCount);
			hotReloadTrace("SaveBinaryIpls: image %d (%s) needs %d inst(s), but only %u fit in section\n",
				imgIdx & 0xFFFFFF, imageName, numAlive, maxInstCount);
			rememberBinaryImage(result->failedImages, &result->numFailedImages, imgIdx);
			return false;
		}
		if(allowStandaloneResize){
			size_t newInstBytes = (size_t)numAlive * sizeof(FileObjectInstance);
			size_t suffixBytes = size > (int)nextOffset ? (size_t)size - nextOffset : 0;
			std::vector<uint8> resizedBuf(hdr->offsetInst + newInstBytes + suffixBytes);
			memcpy(&resizedBuf[0], &writeBuf[0], hdr->offsetInst);
			if(suffixBytes > 0)
				memcpy(&resizedBuf[0] + hdr->offsetInst + newInstBytes, &writeBuf[0] + nextOffset, suffixBytes);
			writeBuf.swap(resizedBuf);
			hdr = (BinaryIplHeader*)&writeBuf[0];
			if(nextOffset == hdr->offsetCarGens)
				hdr->offsetCarGens = hdr->offsetInst + (uint32)newInstBytes;
			instData = numAlive > 0 ? (FileObjectInstance*)(&writeBuf[0] + hdr->offsetInst) : nil;
		}

		int nextIdx = 0;
		rebuiltIndices.assign(imageInsts.size(), -1);
		for(size_t i = 0; i < imageInsts.size(); i++){
			ObjectInst *inst = imageInsts[i];
			if(inst->m_isDeleted){
				(*numDeleted)++;
				continue;
			}
			fillBinaryInstData(&instData[nextIdx], inst);
			rebuiltIndices[i] = nextIdx++;
		}
		// Deleted entries are absent on disk, but keeping unique runtime indices
		// after the live range makes a later Undo deterministic: restored entries
		// are appended instead of colliding with compacted survivors.
		for(size_t i = 0; i < imageInsts.size(); i++)
			if(imageInsts[i]->m_isDeleted)
				rebuiltIndices[i] = nextIdx++;
		hdr->numInst = numAlive;
		modified = true;
	}else{
		for(size_t i = 0; i < imageInsts.size(); i++){
			ObjectInst *inst = imageInsts[i];
			// An already-saved deletion has no slot in the compacted binary IPL.
			// Ignore stale dirty state defensively instead of treating its runtime
			// index (which starts at hdr->numInst) as an in-file index.
			if(inst->m_isDeleted || !inst->m_isDirty)
				continue;
			int idx = inst->m_binInstIndex;
			if(idx < 0 || (uint32)idx >= hdr->numInst){
				log("SaveBinaryIpls: invalid binary inst index %d for image %d (%s)\n",
					idx, imgIdx & 0xFFFFFF, imageName);
				hotReloadTrace("SaveBinaryIpls: invalid binary inst index %d for image %d (%s)\n",
					idx, imgIdx & 0xFFFFFF, imageName);
				rememberBinaryImage(result->failedImages, &result->numFailedImages, imgIdx);
				return false;
			}
			fillBinaryInstData(&instData[idx], inst);
			(*numMoved)++;
			modified = true;
		}
	}

	if(!modified)
		return true;

	memset(hdr->pad20, 0, sizeof(hdr->pad20));

	if(outBuffer){
		outBuffer->swap(writeBuf);
	}

	if(rebuild && rebuiltIndexUpdates){
		for(size_t i = 0; i < imageInsts.size(); i++)
			if(rebuiltIndices[i] >= 0)
				rebuiltIndexUpdates->push_back(std::make_pair(imageInsts[i], rebuiltIndices[i]));
	}

	return true;
}

static bool
BuildBinaryImageByIndex(int32 imgIdx, BinaryIplSaveResult *result, int *numDeleted, int *numMoved,
                        std::vector<uint8> *outBuffer,
                        std::vector<std::pair<ObjectInst*, int>> *rebuiltIndexUpdates)
{
	return BuildBinaryImageByIndexInternal(imgIdx, result, numDeleted, numMoved,
	                                       outBuffer, rebuiltIndexUpdates, false);
}

static bool
BuildBinaryStandaloneImageByIndex(int32 imgIdx, BinaryIplSaveResult *result, int *numDeleted, int *numMoved,
                                  std::vector<uint8> *outBuffer,
                                  std::vector<std::pair<ObjectInst*, int>> *rebuiltIndexUpdates)
{
	return BuildBinaryImageByIndexInternal(imgIdx, result, numDeleted, numMoved,
	                                       outBuffer, rebuiltIndexUpdates, true);
}

static bool
BuildBinaryBackupImageByIndex(int32 imgIdx, BinaryIplSaveResult *result, int *numDeleted, int *numMoved,
                              std::vector<uint8> *outBuffer)
{
	return BuildBinaryImageByIndexInternal(imgIdx, result, numDeleted, numMoved,
	                                       outBuffer, nil, true);
}

static bool
SaveBinaryImageByIndex(int32 imgIdx, BinaryIplSaveResult *result, int *numDeleted, int *numMoved)
{
	std::vector<uint8> writeBuf;
	std::vector<std::pair<ObjectInst*, int>> rebuiltIndexUpdates;
	GameFile *imageFile = GetGameFileFromImage(imgIdx);
	const char *imageName = imageFile && imageFile->name ? imageFile->name : "<unknown>";

	if(!BuildBinaryImageByIndex(imgIdx, result, numDeleted, numMoved, &writeBuf, &rebuiltIndexUpdates))
		return false;
	if(writeBuf.empty())
		return true;
	if(!WriteFileToImage(imgIdx, &writeBuf[0], (int)writeBuf.size())){
		log("SaveBinaryIpls: WriteFileToImage failed for image %d (%s)\n",
			imgIdx & 0xFFFFFF, imageName);
		hotReloadTrace("SaveBinaryIpls: WriteFileToImage failed for image %d (%s)\n",
			imgIdx & 0xFFFFFF, imageName);
		rememberBinaryImage(result->failedImages, &result->numFailedImages, imgIdx);
		return false;
	}
	for(size_t i = 0; i < rebuiltIndexUpdates.size(); i++)
		rebuiltIndexUpdates[i].first->m_binInstIndex = rebuiltIndexUpdates[i].second;
	rememberBinaryImage(result->savedImages, &result->numSavedImages, imgIdx);
	log("Patched binary IPL (image %d, %s)\n", imgIdx & 0xFFFFFF, imageName);
	hotReloadTrace("Patched binary IPL (image %d, %s)\n", imgIdx & 0xFFFFFF, imageName);
	return true;
}

BinaryIplSaveResult
SaveBinaryIpls(const int32 *skipImages, int numSkipImages)
{
	BinaryIplSaveResult result = {};
	int numDeleted = 0, numMoved = 0;
	int32 imagesToProcess[256];
	int numImagesToProcess = 0;
	CPtrNode *p;

	for(p = instances.first; p; p = p->next){
		ObjectInst *inst = (ObjectInst*)p->item;
		if(!binaryInstNeedsSave(inst))
			continue;
		if(skipImages && imageIsInList(inst->m_imageIndex, skipImages, numSkipImages))
			continue;
		rememberBinaryImage(imagesToProcess, &numImagesToProcess, inst->m_imageIndex);
	}

	log("SaveBinaryIpls: %d modified streaming IPL(s) to write back\n", numImagesToProcess);
	if(numImagesToProcess == 0)
		return result;

	if(gSaveDestination == SAVE_DESTINATION_MODLOADER){
		std::vector<PendingSaveFile> pendingFiles;
		std::vector<std::pair<ObjectInst*, int>> rebuiltIndexUpdates;
		int32 imagesQueued[256];
		int numImagesQueued = 0;

		for(int ii = 0; ii < numImagesToProcess; ii++){
			std::vector<uint8> writeBuf;
			std::vector<std::pair<ObjectInst*, int>> imageRebuiltUpdates;
			if(!BuildBinaryStandaloneImageByIndex(imagesToProcess[ii], &result, &numDeleted, &numMoved,
			                                      &writeBuf, &imageRebuiltUpdates))
				continue;
			if(writeBuf.empty())
				continue;

			char exportPath[1024];
			if(!BuildModloaderImageEntryExportPath(imagesToProcess[ii], exportPath, sizeof(exportPath))){
				result.numFailedFiles++;
				rememberBinaryImage(result.failedImages, &result.numFailedImages, imagesToProcess[ii]);
				continue;
			}

			PendingSaveFile pending;
			pending.finalPath = exportPath;
			pending.data.swap(writeBuf);
			pendingFiles.push_back(pending);
			rebuiltIndexUpdates.insert(rebuiltIndexUpdates.end(),
			                           imageRebuiltUpdates.begin(), imageRebuiltUpdates.end());
			rememberBinaryImage(imagesQueued, &numImagesQueued, imagesToProcess[ii]);
		}

		if(!pendingFiles.empty()){
			if(!CommitPendingSaveFiles(pendingFiles)){
				result.numFailedFiles++;
				return result;
			}
			for(size_t i = 0; i < rebuiltIndexUpdates.size(); i++)
				rebuiltIndexUpdates[i].first->m_binInstIndex = rebuiltIndexUpdates[i].second;
			for(int i = 0; i < numImagesQueued; i++)
				rememberBinaryImage(result.savedImages, &result.numSavedImages, imagesQueued[i]);
			ModloaderInit();
		}
	}else{
		for(int ii = 0; ii < numImagesToProcess; ii++)
			SaveBinaryImageByIndex(imagesToProcess[ii], &result, &numDeleted, &numMoved);
	}

	if(numDeleted)
		log("Binary IPLs: %d delete(s) persisted\n", numDeleted);
	if(numMoved)
		log("Binary IPLs: %d updated\n", numMoved);
	if(result.numBlockedEmptyDeletes)
		log("Binary IPLs: %d delete(s) blocked because they would empty a streaming IPL\n",
			result.numBlockedEmptyDeletes);
	if(result.numFailedImages)
		log("Binary IPLs: %d image(s) failed to save\n", result.numFailedImages);
	return result;
}

struct BackupManifestEntry
{
	std::string type;
	std::string logicalPath;
	std::string sourcePath;
	std::string outputPath;
	std::string archiveLogicalPath;
	std::string entryFilename;
};

struct BackupManifestError
{
	std::string scope;
	std::string path;
	std::string reason;
};

static std::string
JoinPathStrings(const std::string &base, const std::string &child)
{
	if(base.empty())
		return child;
	if(child.empty())
		return base;
#ifdef _WIN32
	char sep = '\\';
	if(base.back() == '\\' || base.back() == '/')
		return base + child;
#else
	char sep = '/';
	if(base.back() == '/')
		return base + child;
#endif
	return base + sep + child;
}

static void
NormalizeBackupPath(const char *in, char *out, size_t outSize)
{
	size_t j = 0;
	if(outSize == 0)
		return;
	if(in == nil){
		out[0] = '\0';
		return;
	}
	for(size_t i = 0; in[i] != '\0' && j + 1 < outSize; i++){
		char c = in[i];
		if(c == '\\')
			c = '/';
		if(j == 0 && c == '/')
			continue;
		out[j++] = c;
	}
	out[j] = '\0';
}

static bool
PathExists(const char *path)
{
	struct stat st;
	return path && stat(path, &st) == 0;
}

static bool
IsDirectoryPath(const char *path)
{
	struct stat st;
	if(path == nil || stat(path, &st) != 0)
		return false;
#ifdef _WIN32
	return (st.st_mode & _S_IFDIR) != 0;
#else
	return S_ISDIR(st.st_mode);
#endif
}

static bool
RemoveDirectoryRecursive(const char *path)
{
	if(path == nil || path[0] == '\0' || !IsDirectoryPath(path))
		return false;

#ifdef _WIN32
	std::string pattern = JoinPathStrings(path, "*");
	WIN32_FIND_DATAA entry;
	HANDLE handle = FindFirstFileA(pattern.c_str(), &entry);
	if(handle != INVALID_HANDLE_VALUE){
		do{
			if(strcmp(entry.cFileName, ".") == 0 || strcmp(entry.cFileName, "..") == 0)
				continue;
			std::string childPath = JoinPathStrings(path, entry.cFileName);
			if(entry.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY){
				if(!RemoveDirectoryRecursive(childPath.c_str())){
					FindClose(handle);
					return false;
				}
			}else if(DeleteFileA(childPath.c_str()) == 0){
				FindClose(handle);
				return false;
			}
		}while(FindNextFileA(handle, &entry));
		FindClose(handle);
	}
	return RemoveDirectoryA(path) != 0;
#else
	DIR *d = opendir(path);
	if(d){
		dirent *ent;
		while((ent = readdir(d)) != nil){
			if(strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0)
				continue;
			std::string childPath = JoinPathStrings(path, ent->d_name);
			if(IsDirectoryPath(childPath.c_str())){
				if(!RemoveDirectoryRecursive(childPath.c_str())){
					closedir(d);
					return false;
				}
			}else if(remove(childPath.c_str()) != 0){
				closedir(d);
				return false;
			}
		}
		closedir(d);
	}
	return rmdir(path) == 0;
#endif
}

static void
ListSubdirectories(const char *path, std::vector<std::string> &dirs)
{
	dirs.clear();
	if(path == nil || !IsDirectoryPath(path))
		return;

#ifdef _WIN32
	std::string pattern = JoinPathStrings(path, "*");
	WIN32_FIND_DATAA entry;
	HANDLE handle = FindFirstFileA(pattern.c_str(), &entry);
	if(handle == INVALID_HANDLE_VALUE)
		return;
	do{
		if(strcmp(entry.cFileName, ".") == 0 || strcmp(entry.cFileName, "..") == 0)
			continue;
		if(entry.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
			dirs.push_back(entry.cFileName);
	}while(FindNextFileA(handle, &entry));
	FindClose(handle);
#else
	DIR *d = opendir(path);
	if(d == nil)
		return;
	dirent *ent;
	while((ent = readdir(d)) != nil){
		if(strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0)
			continue;
		std::string childPath = JoinPathStrings(path, ent->d_name);
		if(IsDirectoryPath(childPath.c_str()))
			dirs.push_back(ent->d_name);
	}
	closedir(d);
#endif
}

static void
BuildTimestampString(char *dst, size_t size)
{
	time_t now = time(nil);
	struct tm tmNow;
#ifdef _WIN32
	localtime_s(&tmNow, &now);
#else
	localtime_r(&now, &tmNow);
#endif
	strftime(dst, size, "%Y-%m-%d_%H-%M-%S", &tmNow);
}

static bool
BuildUniqueSnapshotDir(const char *rootDir, char *dst, size_t size)
{
	char timestamp[64];
	BuildTimestampString(timestamp, sizeof(timestamp));
	for(int attempt = 0; attempt < 100; attempt++){
		if(attempt == 0){
			if(snprintf(dst, size, "%s/%s", rootDir, timestamp) >= (int)size)
				return false;
		}else{
			if(snprintf(dst, size, "%s/%s_%02d", rootDir, timestamp, attempt) >= (int)size)
				return false;
		}
		if(!PathExists(dst))
			return true;
	}
	return false;
}

static bool
BuildStreamingFamilyPrefixForBackup(const char *scenePath, char *prefix, size_t size)
{
	const char *filename, *ext, *s;
	char *t;

	if(scenePath == nil || prefix == nil || size < 8)
		return false;

	filename = strrchr(scenePath, '\\');
	if(filename == nil)
		filename = strrchr(scenePath, '/');
	if(filename == nil)
		filename = scenePath - 1;
	ext = strchr(filename+1, '.');
	if(ext == nil)
		return false;

	t = prefix;
	for(s = filename+1; s != ext && (size_t)(t - prefix) < size - 8; s++)
		*t++ = *s;
	*t = '\0';
	strcat(prefix, "_stream");
	return true;
}

static bool
SceneHasRelatedStreamingFamilyForBackup(const char *scenePath)
{
	char prefix[256];
	if(!isSA() || !BuildStreamingFamilyPrefixForBackup(scenePath, prefix, sizeof(prefix)))
		return false;

	for(CPtrNode *p = instances.first; p; p = p->next){
		ObjectInst *inst = (ObjectInst*)p->item;
		if(inst->m_imageIndex < 0 || inst->m_file == nil)
			continue;
		if(rw::strncmp_ci(inst->m_file->name, prefix, strlen(prefix)) == 0)
			return true;
	}
	return false;
}

static bool
InstanceBelongsToStreamingFamilyForBackup(ObjectInst *inst, const char *scenePath)
{
	char prefix[256];

	if(inst == nil || inst->m_file == nil || scenePath == nil)
		return false;
	if(inst->m_imageIndex < 0)
		return LogicalPathEquals(inst->m_file->name, scenePath);
	if(!BuildStreamingFamilyPrefixForBackup(scenePath, prefix, sizeof(prefix)))
		return false;
	return rw::strncmp_ci(inst->m_file->name, prefix, strlen(prefix)) == 0;
}

static bool
textInstNeedsBackup(ObjectInst *inst)
{
	return inst &&
		(inst->m_isDirty ||
		 inst->m_isAdded ||
		 !inst->m_savedStateValid ||
		 inst->m_isDeleted != inst->m_wasSavedDeleted);
}

static bool
sceneNeedsBackup(const char *scenePath)
{
	if(scenePath == nil)
		return false;

	for(CPtrNode *p = instances.first; p; p = p->next){
		ObjectInst *inst = (ObjectInst*)p->item;
		if(inst == nil || inst->m_file == nil || inst->m_imageIndex >= 0)
			continue;
		if(!LogicalPathEquals(inst->m_file->name, scenePath))
			continue;
		if(textInstNeedsBackup(inst))
			return true;
	}

	if(!SceneHasRelatedStreamingFamilyForBackup(scenePath))
		return false;

	for(CPtrNode *p = instances.first; p; p = p->next){
		ObjectInst *inst = (ObjectInst*)p->item;
		if(!InstanceBelongsToStreamingFamilyForBackup(inst, scenePath))
			continue;
		if(inst->m_imageIndex >= 0){
			if(binaryInstNeedsSave(inst))
				return true;
		}else if(textInstNeedsBackup(inst))
			return true;
	}
	return false;
}

static bool
BuildBackupTextRelativePath(const char *logicalPath, std::string &relativePath)
{
	char normalized[512];
	NormalizeBackupPath(logicalPath, normalized, sizeof(normalized));
	if(normalized[0] == '\0')
		return false;
	relativePath = "text/";
	relativePath += normalized;
	return true;
}

static bool
BuildBackupBinaryRelativePath(int32 imgIdx, std::string &relativePath, std::string &archiveLogicalPath,
                              std::string &entryFilename)
{
	GameFile *file = GetGameFileFromImage(imgIdx);
	const char *archiveLogicalName = GetCdImageLogicalName(imgIdx);
	char normalizedArchive[512];

	if(file == nil || file->name == nil || archiveLogicalName == nil)
		return false;
	NormalizeBackupPath(archiveLogicalName, normalizedArchive, sizeof(normalizedArchive));
	if(normalizedArchive[0] == '\0')
		return false;

	entryFilename = file->name;
	entryFilename += ".ipl";
	archiveLogicalPath = normalizedArchive;
	relativePath = "streaming/";
	relativePath += archiveLogicalPath;
	relativePath += "/";
	relativePath += entryFilename;
	return true;
}

static bool
BuildBackupSaPathRelativePath(const char *logicalPath, std::string &relativePath)
{
	char normalized[512];
	NormalizeBackupPath(logicalPath, normalized, sizeof(normalized));
	if(normalized[0] == '\0')
		return false;
	relativePath = "sa_paths/";
	relativePath += normalized;
	return true;
}

static bool
IsCustomIplLogicalPath(const char *path)
{
	char normalized[256];
	NormalizeBackupPath(path, normalized, sizeof(normalized));
	return rw::strncmp_ci(normalized, "data/maps/custom.ipl", 20) == 0 &&
	       normalized[20] == '\0';
}

static void
AddBackupError(std::vector<BackupManifestError> &errors, AutomaticBackupResult *result,
               const char *scope, const char *path, const char *reason)
{
	BackupManifestError entry;
	entry.scope = scope ? scope : "";
	entry.path = path ? path : "";
	entry.reason = reason ? reason : "";
	errors.push_back(entry);
	if(result){
		result->hadWarnings = true;
		result->numErrors++;
	}
}

static bool
QueueTextBackupFile(const char *scenePath, ObjectInst **insts, int numInsts, bool compactDeletes,
                    const char *snapshotDir, std::vector<PendingSaveFile> &pendingFiles,
                    std::vector<BackupManifestEntry> &entries, AutomaticBackupResult *result)
{
	std::string out;
	std::string relativePath;
	char sourcePath[1024];

	if(!BuildSceneFileContents(scenePath, insts, numInsts, compactDeletes, out))
		return false;
	if(!BuildBackupTextRelativePath(scenePath, relativePath))
		return false;

	ResolveSceneReadPath(scenePath, sourcePath, sizeof(sourcePath));

	PendingSaveFile pending;
	pending.finalPath = JoinPathStrings(snapshotDir, relativePath);
	pending.data.assign(out.begin(), out.end());
	pendingFiles.push_back(pending);

	BackupManifestEntry entry;
	entry.type = "text";
	entry.logicalPath = scenePath;
	entry.sourcePath = sourcePath;
	entry.outputPath = relativePath;
	entries.push_back(entry);
	if(result)
		result->numTextFiles++;
	return true;
}

static bool
QueueBinaryBackupFile(int32 imgIdx, const std::vector<uint8> &data, const char *snapshotDir,
                      std::vector<PendingSaveFile> &pendingFiles, std::vector<BackupManifestEntry> &entries,
                      AutomaticBackupResult *result)
{
	std::string relativePath, archiveLogicalPath, entryFilename;
	GameFile *file = GetGameFileFromImage(imgIdx);
	const char *sourcePath;

	if(data.empty())
		return true;
	if(!BuildBackupBinaryRelativePath(imgIdx, relativePath, archiveLogicalPath, entryFilename))
		return false;

	sourcePath = file && file->sourcePath ? file->sourcePath : GetCdImageSourcePath(imgIdx);

	PendingSaveFile pending;
	pending.finalPath = JoinPathStrings(snapshotDir, relativePath);
	pending.data = data;
	pendingFiles.push_back(pending);

	BackupManifestEntry entry;
	entry.type = "binary";
	entry.logicalPath = file && file->name ? file->name : "";
	entry.sourcePath = sourcePath ? sourcePath : "";
	entry.outputPath = relativePath;
	entry.archiveLogicalPath = archiveLogicalPath;
	entry.entryFilename = entryFilename;
	entries.push_back(entry);
	if(result)
		result->numBinaryFiles++;
	return true;
}

static bool
QueueSaPathBackupFile(const SAPaths::BackupFile &src, const char *snapshotDir,
                      std::vector<PendingSaveFile> &pendingFiles,
                      std::vector<BackupManifestEntry> &entries,
                      AutomaticBackupResult *result)
{
	std::string relativePath;
	if(src.data.empty())
		return true;
	if(!BuildBackupSaPathRelativePath(src.logicalPath, relativePath))
		return false;

	PendingSaveFile pending;
	pending.finalPath = JoinPathStrings(snapshotDir, relativePath);
	pending.data = src.data;
	pendingFiles.push_back(pending);

	BackupManifestEntry entry;
	entry.type = "sa_path";
	entry.logicalPath = src.logicalPath;
	entry.sourcePath = src.sourcePath;
	entry.outputPath = relativePath;
	entries.push_back(entry);
	if(result)
		result->numBinaryFiles++;
	return true;
}

static bool
QueueSceneBackupSnapshot(const char *filename, const char *snapshotDir,
                         std::vector<PendingSaveFile> &pendingFiles,
                         std::vector<BackupManifestEntry> &entries,
                         std::vector<BackupManifestError> &errors,
                         AutomaticBackupResult *result,
                         int32 *queuedImages, int *numQueuedImages)
{
	CPtrNode *p;
	ObjectInst *inst;
	int numInsts = 0;
	ObjectInst *fileInsts[8096];

	for(p = instances.first; p; p = p->next){
		inst = (ObjectInst*)p->item;
		if(inst->m_file && LogicalPathEquals(inst->m_file->name, filename))
			fileInsts[numInsts++] = inst;
	}

	if(numInsts == 0)
		return true;

	for(int i = 0; i < numInsts - 1; i++)
		for(int j = i + 1; j < numInsts; j++)
			if(fileInsts[i]->m_iplIndex > fileInsts[j]->m_iplIndex){
				ObjectInst *tmp = fileInsts[i];
				fileInsts[i] = fileInsts[j];
				fileInsts[j] = tmp;
			}

	int32 relatedImages[256];
	int numRelatedImages = CollectRelatedStreamingImages(filename, relatedImages, 256);

	if(numRelatedImages == 0)
		return QueueTextBackupFile(filename, fileInsts, numInsts, false, snapshotDir, pendingFiles, entries, result);

	struct SavedTextState
	{
		ObjectInst *inst;
		int oldIplIndex;
		int oldLodId;
		ObjectInst *oldLod;
	};
	struct SavedBinaryState
	{
		ObjectInst *inst;
		int oldLodId;
		ObjectInst *oldLod;
		bool oldDirty;
		int oldBinInstIndex;
	};

	int maxOldIndex = -1;
	for(int i = 0; i < numInsts; i++)
		if(fileInsts[i]->m_iplIndex > maxOldIndex)
			maxOldIndex = fileInsts[i]->m_iplIndex;

	std::vector<int> oldToNew(maxOldIndex+1, -1);
	std::vector<ObjectInst*> oldTextInsts(maxOldIndex+1, nil);
	std::vector<SavedTextState> textStates;
	std::vector<SavedBinaryState> binaryStates;
	ObjectInst *activeTextInsts[8096];
	int numActiveTextInsts = 0;

	for(int i = 0; i < numInsts; i++){
		inst = fileInsts[i];
		if(inst->m_iplIndex >= 0 && inst->m_iplIndex <= maxOldIndex)
			oldTextInsts[inst->m_iplIndex] = inst;
	}

	std::vector<ObjectInst*> projectedOrphanLods =
		CollectProjectedOrphanLods(filename, oldTextInsts, relatedImages, numRelatedImages);
	ScopedLodDeletionProjection orphanProjection(projectedOrphanLods);

	for(int i = 0; i < numInsts; i++){
		inst = fileInsts[i];
		if(inst->m_isDeleted)
			continue;
		oldToNew[inst->m_iplIndex] = numActiveTextInsts;
		activeTextInsts[numActiveTextInsts++] = inst;
	}

	for(int i = 0; i < numActiveTextInsts; i++){
		inst = activeTextInsts[i];
		textStates.push_back({ inst, inst->m_iplIndex, inst->m_lodId, inst->m_lod });
		int oldLodId = inst->m_lodId;
		if(oldLodId >= 0 &&
		   oldLodId <= maxOldIndex &&
		   oldTextInsts[oldLodId] &&
		   !oldTextInsts[oldLodId]->m_isDeleted){
			inst->m_lod = oldTextInsts[oldLodId];
			inst->m_lodId = oldToNew[oldLodId];
		}else{
			inst->m_lod = nil;
			inst->m_lodId = -1;
		}
	}

	for(p = instances.first; p; p = p->next){
		inst = (ObjectInst*)p->item;
		if(inst->m_imageIndex < 0)
			continue;
		if(!IsImageInList(inst->m_imageIndex, relatedImages, numRelatedImages))
			continue;

		binaryStates.push_back({ inst, inst->m_lodId, inst->m_lod, inst->m_isDirty, inst->m_binInstIndex });
		int oldLodId = inst->m_lodId;
		if(oldLodId >= 0 &&
		   oldLodId <= maxOldIndex &&
		   oldTextInsts[oldLodId] &&
		   !oldTextInsts[oldLodId]->m_isDeleted){
			inst->m_lod = oldTextInsts[oldLodId];
			inst->m_lodId = oldToNew[oldLodId];
		}else{
			inst->m_lod = nil;
			inst->m_lodId = -1;
		}
		if(!inst->m_isDeleted && inst->m_lodId != oldLodId)
			inst->m_isDirty = true;
	}

	bool ok = true;
	int numDeleted = 0;
	int numMoved = 0;
	int localTextFiles = 0;
	int localBinaryFiles = 0;
	std::vector<PendingSaveFile> familyPendingFiles;
	std::vector<BackupManifestEntry> familyEntries;
	std::vector<int32> familyImages;
	for(int i = 0; i < numRelatedImages && ok; i++){
		std::vector<uint8> writeBuf;
		BinaryIplSaveResult buildResult = {};
		if(!BuildBinaryBackupImageByIndex(relatedImages[i], &buildResult, &numDeleted, &numMoved, &writeBuf)){
			AddBackupError(errors, result, "family", filename, "failed_to_build_related_binary");
			ok = false;
			break;
		}
		AutomaticBackupResult localResult = {};
		if(!QueueBinaryBackupFile(relatedImages[i], writeBuf, snapshotDir, familyPendingFiles, familyEntries, &localResult)){
			AddBackupError(errors, result, "family", filename, "failed_to_queue_related_binary");
			ok = false;
			break;
		}
		localBinaryFiles += localResult.numBinaryFiles;
		familyImages.push_back(relatedImages[i]);
	}

	if(ok){
		AutomaticBackupResult localResult = {};
		if(!QueueTextBackupFile(filename, fileInsts, numInsts, true, snapshotDir, familyPendingFiles, familyEntries, &localResult)){
			AddBackupError(errors, result, "family", filename, "failed_to_queue_text_scene");
			ok = false;
		}else
			localTextFiles += localResult.numTextFiles;
	}

	for(size_t i = 0; i < textStates.size(); i++){
		textStates[i].inst->m_iplIndex = textStates[i].oldIplIndex;
		textStates[i].inst->m_lodId = textStates[i].oldLodId;
		textStates[i].inst->m_lod = textStates[i].oldLod;
	}
	for(size_t i = 0; i < binaryStates.size(); i++){
		binaryStates[i].inst->m_lodId = binaryStates[i].oldLodId;
		binaryStates[i].inst->m_lod = binaryStates[i].oldLod;
		binaryStates[i].inst->m_isDirty = binaryStates[i].oldDirty;
		binaryStates[i].inst->m_binInstIndex = binaryStates[i].oldBinInstIndex;
	}

	if(ok){
		pendingFiles.insert(pendingFiles.end(), familyPendingFiles.begin(), familyPendingFiles.end());
		entries.insert(entries.end(), familyEntries.begin(), familyEntries.end());
		for(size_t i = 0; i < familyImages.size(); i++)
			rememberBinaryImage(queuedImages, numQueuedImages, familyImages[i]);
		if(result){
			result->numTextFiles += localTextFiles;
			result->numBinaryFiles += localBinaryFiles;
		}
	}

	return ok;
}

static bool
QueueStandaloneBinaryBackupSnapshot(int32 imgIdx, const char *snapshotDir,
                                    std::vector<PendingSaveFile> &pendingFiles,
                                    std::vector<BackupManifestEntry> &entries,
                                    std::vector<BackupManifestError> &errors,
                                    AutomaticBackupResult *result)
{
	std::vector<uint8> writeBuf;
	int numDeleted = 0;
	int numMoved = 0;
	BinaryIplSaveResult buildResult = {};

	if(!BuildBinaryBackupImageByIndex(imgIdx, &buildResult, &numDeleted, &numMoved, &writeBuf)){
		const char *logicalName = GetGameFileFromImage(imgIdx) && GetGameFileFromImage(imgIdx)->name ?
			GetGameFileFromImage(imgIdx)->name : "";
		AddBackupError(errors, result, "binary", logicalName, "failed_to_build_binary_snapshot");
		return false;
	}
	if(!QueueBinaryBackupFile(imgIdx, writeBuf, snapshotDir, pendingFiles, entries, result)){
		const char *logicalName = GetGameFileFromImage(imgIdx) && GetGameFileFromImage(imgIdx)->name ?
			GetGameFileFromImage(imgIdx)->name : "";
		AddBackupError(errors, result, "binary", logicalName, "failed_to_queue_binary_snapshot");
		return false;
	}
	return true;
}

static void
BuildBackupManifest(std::string &out, const AutomaticBackupResult &result,
                    const std::vector<BackupManifestEntry> &entries,
                    const std::vector<BackupManifestError> &errors)
{
	out.clear();
	out += "format automatic_backup_v1\n";
	out += "save_destination ";
	out += gSaveDestination == SAVE_DESTINATION_MODLOADER ? "modloader\n" : "original_files\n";
	out += "text_files " + std::to_string(result.numTextFiles) + "\n";
	out += "binary_files " + std::to_string(result.numBinaryFiles) + "\n";
	out += "errors " + std::to_string(result.numErrors) + "\n";

	bool hasCustomIpl = false;
	for(size_t i = 0; i < entries.size(); i++)
		if(entries[i].type == "text" && IsCustomIplLogicalPath(entries[i].logicalPath.c_str())){
			hasCustomIpl = true;
			break;
		}
	out += std::string("custom_ipl_present ") + (hasCustomIpl ? "1\n" : "0\n");
	out += "\n";

	for(size_t i = 0; i < entries.size(); i++){
		const BackupManifestEntry &entry = entries[i];
		out += "entry\n";
		out += "type " + entry.type + "\n";
		out += "logical " + entry.logicalPath + "\n";
		out += "source " + entry.sourcePath + "\n";
		out += "output " + entry.outputPath + "\n";
		if(!entry.archiveLogicalPath.empty())
			out += "archive " + entry.archiveLogicalPath + "\n";
		if(!entry.entryFilename.empty())
			out += "entry_filename " + entry.entryFilename + "\n";
		out += "end\n\n";
	}

	for(size_t i = 0; i < errors.size(); i++){
		const BackupManifestError &error = errors[i];
		out += "error\n";
		out += "scope " + error.scope + "\n";
		out += "path " + error.path + "\n";
		out += "reason " + error.reason + "\n";
		out += "end\n\n";
	}
}

static void
PruneAutomaticBackupSnapshots(const char *rootDir, int keepCount)
{
	if(rootDir == nil || keepCount <= 0)
		return;

	std::vector<std::string> dirs;
	ListSubdirectories(rootDir, dirs);
	if((int)dirs.size() <= keepCount)
		return;

	std::sort(dirs.begin(), dirs.end(), std::greater<std::string>());
	for(size_t i = (size_t)keepCount; i < dirs.size(); i++){
		std::string fullPath = JoinPathStrings(rootDir, dirs[i]);
		RemoveDirectoryRecursive(fullPath.c_str());
	}
}

AutomaticBackupResult
CreateAutomaticBackup(const char *rootDir, int keepCount)
{
	AutomaticBackupResult result = {};
	std::vector<PendingSaveFile> pendingFiles;
	std::vector<BackupManifestEntry> entries;
	std::vector<BackupManifestError> errors;
	std::vector<std::string> checkedScenes;
	int32 queuedImages[256];
	int numQueuedImages = 0;
	char snapshotDir[1024];

	if(rootDir == nil || rootDir[0] == '\0')
		return result;
	if(keepCount < 1)
		keepCount = 1;
	if(!BuildUniqueSnapshotDir(rootDir, snapshotDir, sizeof(snapshotDir))){
		result.hadWarnings = true;
		result.numErrors = 1;
		return result;
	}

	for(CPtrNode *p = instances.first; p; p = p->next){
		ObjectInst *inst = (ObjectInst*)p->item;
		if(inst == nil || inst->m_file == nil || inst->m_imageIndex >= 0)
			continue;

		bool alreadyChecked = false;
		for(size_t i = 0; i < checkedScenes.size(); i++)
			if(checkedScenes[i] == inst->m_file->name){
				alreadyChecked = true;
				break;
			}
		if(alreadyChecked)
			continue;
		checkedScenes.push_back(inst->m_file->name);

		if(sceneNeedsBackup(inst->m_file->name))
			QueueSceneBackupSnapshot(inst->m_file->name, snapshotDir, pendingFiles, entries, errors,
			                         &result, queuedImages, &numQueuedImages);
	}

	for(CPtrNode *p = instances.first; p; p = p->next){
		ObjectInst *inst = (ObjectInst*)p->item;
		if(inst == nil || !binaryInstNeedsSave(inst))
			continue;
		if(IsImageInList(inst->m_imageIndex, queuedImages, numQueuedImages))
			continue;
		if(QueueStandaloneBinaryBackupSnapshot(inst->m_imageIndex, snapshotDir, pendingFiles, entries, errors, &result))
			rememberBinaryImage(queuedImages, &numQueuedImages, inst->m_imageIndex);
	}

	if(SAPaths::HasDirtyAreas()){
		std::vector<SAPaths::BackupFile> saPathFiles;
		if(!SAPaths::CollectDirtyAreaBackupFiles(saPathFiles)){
			AddBackupError(errors, &result, "sa_path", "models/gta3.img", "failed_to_collect_dirty_sa_paths");
		}else{
			for(size_t i = 0; i < saPathFiles.size(); i++)
				if(!QueueSaPathBackupFile(saPathFiles[i], snapshotDir, pendingFiles, entries, &result))
					AddBackupError(errors, &result, "sa_path", saPathFiles[i].logicalPath, "failed_to_queue_dirty_sa_path");
		}
	}

	if(pendingFiles.empty() && errors.empty())
		return result;
	if(entries.empty())
		return result;

	std::string manifest;
	BuildBackupManifest(manifest, result, entries, errors);
	PendingSaveFile manifestFile;
	manifestFile.finalPath = JoinPathStrings(snapshotDir, "manifest.txt");
	manifestFile.data.assign(manifest.begin(), manifest.end());
	pendingFiles.push_back(manifestFile);

	if(!CommitPendingSaveFiles(pendingFiles)){
		result.hadWarnings = true;
		result.numErrors++;
		result.createdSnapshot = false;
		result.snapshotPath[0] = '\0';
		return result;
	}

	result.createdSnapshot = true;
	strncpy(result.snapshotPath, snapshotDir, sizeof(result.snapshotPath));
	result.snapshotPath[sizeof(result.snapshotPath)-1] = '\0';
	PruneAutomaticBackupSnapshots(rootDir, keepCount);
	return result;
}

}

// PTX (OptiX 6 dialect) -> GLSL translator
#pragma once
#include <cstdint>
#include <map>
#include <memory>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

// A vector whose element access is always range checked. Program files come from disk, so a damaged one must end in
// an error message and never in a read or write outside the array.
template <class T> struct Vec : std::vector<T> {
    typedef std::vector<T> Base;
    using Base::Base;
    Vec() {}
    T& operator[](size_t i) {
        return Base::at(i);
    }
    const T& operator[](size_t i) const {
        return Base::at(i);
    }
    T& back() {
        return Base::at(Base::size() - 1);
    }
    const T& back() const {
        return Base::at(Base::size() - 1);
    }
    void pop_back() {
        back();
        Base::pop_back();
    }
};

enum class SymKind { Buffer, Data, TexRef, Const, Attribute, Payload, LaunchIndex, LaunchDim, CurrentRay, IsectDist, Internal };

struct Symbol {
    std::string name;
    SymKind kind = SymKind::Data;
    uint32_t size = 0;              // bytes
    Vec<uint8_t> init;
    std::string attr;               // attribute name for SymKind::Attribute
    bool hasTypeInfo = false;
};

struct Statement {
    std::string guard;              // "", "%p1" or "!%p1"
    std::string op;
    Vec<std::string> args;
};

struct BasicBlock {
    std::string label;
    Vec<Statement> code;
    std::string cond;               // GLSL-less guard of the terminating branch, empty if unconditional
    int succTrue = -1;              // branch target
    int succFalse = -1;             // fallthrough
    bool ret = false;
};

struct PtxEntry {
    std::string name;
    Vec<std::pair<std::string, int>> params;    // name, size
    Vec<BasicBlock> blocks;
    uint32_t depotSize = 0;
};

struct PtxModule {
    std::string file;
    std::map<std::string, Symbol> syms;
    std::map<std::string, PtxEntry> entries;
    static std::shared_ptr<PtxModule> parse(const std::string& file, const std::string& text);
};

// One program (module + entry). Variables it needs from the host are laid out in a flat word record.
struct ProgramInfo {
    std::shared_ptr<PtxModule> mod;
    const PtxEntry* entry = nullptr;
    struct VarSlot { std::string name; SymKind kind; uint32_t word; uint32_t words; };
    Vec<VarSlot> slots;
    uint32_t recordWords = 0;
    int payloadWords = 0;
    static std::shared_ptr<ProgramInfo> create(std::shared_ptr<PtxModule> mod, const std::string& entry);
};
typedef std::shared_ptr<ProgramInfo> ProgramRef;

struct HitKind {
    bool triangles = true;
    ProgramRef attrib;              // triangles only, may be null
    ProgramRef isect;               // custom primitives, and triangles of meshes that bring their own intersection program
    Vec<ProgramRef> anyHit;     // per ray type
    Vec<ProgramRef> closestHit; // per ray type
};

struct LinkInput {
    ProgramRef raygen;
    Vec<ProgramRef> miss;
    Vec<HitKind> kinds;
    ProgramRef bbox;                // if set, generate a bounding box shader instead
    bool floatControls = false;
};

struct LinkOutput {
    std::string glsl;
    // Word offsets into the variable buffer. The header occupies the first kHeaderWords words.
    std::map<ProgramInfo*, uint32_t> globalRecords;     // raygen + miss
    std::map<ProgramInfo*, uint32_t> instanceRecords;   // relative to the instance record
    uint32_t instanceBase = 0;
    uint32_t instanceStride = 0;
    bool usesTrace = false;
    uint32_t stateWords = 0;        // per pixel, if the ray generation program can stop in its sampling loop and go on later
};

static const uint32_t kStateHeaderWords = 4;

static const uint32_t kHeaderWords = 16;
static const uint32_t kBufferRecordWords = 8;

LinkOutput linkPrograms(const LinkInput& in);

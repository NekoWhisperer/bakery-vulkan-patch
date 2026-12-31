#include "ptx.hpp"
#include <algorithm>
#include <cstring>
#include <functional>
#include <sstream>

using std::string;

static void fail(const string& s) {
    throw std::runtime_error(s);
}

static string trim(const string& s) {
    size_t a = s.find_first_not_of(" \t\r\n");
    if (a == string::npos) {
        return "";
    }
    size_t b = s.find_last_not_of(" \t\r\n");
    return s.substr(a, b - a + 1);
}

static bool startsWith(const string& s, const char* p) {
    return s.compare(0, strlen(p), p) == 0;
}

static Vec<string> splitArgs(const string& s) {
    Vec<string> out;
    int depth = 0;
    string cur;
    for (char c : s) {
        if (c == '(' || c == '{' || c == '[') {
            depth++;
        }
        if (c == ')' || c == '}' || c == ']') {
            depth--;
        }
        if (c == ',' && depth == 0) {
            out.push_back(trim(cur));
            cur.clear();
        } else {
            cur += c;
        }
    }
    cur = trim(cur);
    if (!cur.empty()) {
        out.push_back(cur);
    }
    return out;
}

static Vec<string> splitDots(const string& s) {
    Vec<string> out;
    size_t p = 0;
    while (true) {
        size_t q = s.find('.', p);
        out.push_back(s.substr(p, q == string::npos ? q : q - p));
        if (q == string::npos) {
            return out;
        }
        p = q + 1;
    }
}

static string itos(long long v) {
    return std::to_string(v);
}

// ---------------------------------------------------------------- parsing

static int typeSize(const string& t) {
    if (t == "b8" || t == "u8" || t == "s8") {
        return 1;
    }
    if (t == "b16" || t == "u16" || t == "s16" || t == "f16") {
        return 2;
    }
    if (t == "b32" || t == "u32" || t == "s32" || t == "f32") {
        return 4;
    }
    if (t == "b64" || t == "u64" || t == "s64" || t == "f64") {
        return 8;
    }
    return 0;
}

static void parseGlobal(PtxModule& m, const string& st, std::map<string, Vec<uint8_t>>& semantics, std::set<string>& typeinfos) {
    // .global .align 4 .b8 name[12] = {..}   |  .global .texref name
    // a stream hides running out of memory unless it is told not to, and then text is cut off
    std::istringstream is(st);
    is.exceptions(std::ios::badbit);
    string tok, type, name;
    bool texref = false;
    string rest;
    while (is >> tok) {
        if (tok == ".align") {
            is >> tok;
        } else if (tok[0] == '.') {
            if (tok == ".texref") {
                texref = true;
            } else if (typeSize(tok.substr(1))) {
                type = tok.substr(1);
            }
        } else {
            name = tok;
            std::getline(is, rest);
            break;
        }
    }
    Symbol s;
    uint32_t count = 1;
    size_t br = name.find('[');
    if (br != string::npos) {
        count = (uint32_t)strtoul(name.c_str() + br + 1, nullptr, 10);
        name = name.substr(0, br);
    }
    s.name = name;
    if (count > 65536) {
        fail("array size out of range: " + name);
    }
    s.size = texref ? 4 : count * typeSize(type);
    size_t eq = rest.find('=');
    if (eq != string::npos) {
        string v = rest.substr(eq + 1);
        for (char& c : v) {
            if (c == '{' || c == '}' || c == ',') {
                c = ' ';
            }
        }
        std::istringstream vs(v);
        vs.exceptions(std::ios::badbit);
        long long x;
        int es = std::max(1, typeSize(type));
        while (vs >> x) {
            for (int i = 0; i < es; i++) {
                s.init.push_back((uint8_t)((unsigned long long)x >> (8 * i)));
            }
        }
    }
    const char* semPrefix = "_ZN21rti_internal_semantic";
    const char* tiPrefix = "_ZN21rti_internal_typeinfo";
    auto unmangle = [](const string& n, size_t pre) {
        size_t p = pre;
        size_t len = 0;
        while (p < n.size() && isdigit((unsigned char)n[p])) {
            len = len * 10 + (n[p++] - '0');
        }
        return n.substr(p, len);
    };
    if (startsWith(name, semPrefix)) {
        semantics[unmangle(name, strlen(semPrefix))] = s.init;
        return;
    }
    if (startsWith(name, tiPrefix)) {
        typeinfos.insert(unmangle(name, strlen(tiPrefix)));
        return;
    }
    if (name.find("rti_internal_") != string::npos) {
        s.kind = SymKind::Internal;
        s.init.clear();
    } else if (startsWith(st, ".const") || name[0] == '$') {
        s.kind = SymKind::Const;
        s.init.resize(s.size);
    } else if (texref) {
        s.kind = SymKind::TexRef;
    } else if (type == "b8" && count == 1) {
        s.kind = SymKind::Buffer;
    }
    m.syms[name] = s;
}

static void parseBody(PtxEntry& e, const string& body) {
    Vec<BasicBlock> blocks(1);
    std::map<string, int> labels;
    Vec<std::pair<string, string>> pending;     // per block: target label
    Vec<string> targets(1);
    bool terminated = false;
    auto newBlock = [&]() {
        blocks.emplace_back();
        targets.emplace_back();
    };
    size_t p = 0;
    while (p < body.size()) {
        size_t q = body.find(';', p);
        if (q == string::npos) {
            break;
        }
        string st = trim(body.substr(p, q - p));
        p = q + 1;
        // leading scope braces and labels
        while (true) {
            st = trim(st);
            if (st.empty()) {
                break;
            }
            if (st[0] == '{' || st[0] == '}') {
                st = st.substr(1);
                continue;
            }
            size_t k = 0;
            while (k < st.size() && (isalnum((unsigned char)st[k]) || st[k] == '_' || st[k] == '$')) {
                k++;
            }
            if (k > 0 && k < st.size() && st[k] == ':') {
                bool emptyBlock = blocks.back().code.empty() && blocks.back().label.empty() && !terminated && targets.back().empty();
                if (!emptyBlock || blocks.size() == 1) {
                    if (!terminated && blocks.back().succFalse == -1 && !blocks.back().ret) {
                        blocks.back().succFalse = (int)blocks.size();
                    }
                    newBlock();
                }
                blocks.back().label = st.substr(0, k);
                labels[blocks.back().label] = (int)blocks.size() - 1;
                terminated = false;
                st = st.substr(k + 1);
                continue;
            }
            break;
        }
        if (st.empty() || startsWith(st, ".pragma") || startsWith(st, ".reg") || startsWith(st, ".param")) {
            continue;
        }
        if (startsWith(st, ".local")) {
            size_t b = st.find('[');
            unsigned long n = b == string::npos ? 0 : strtoul(st.c_str() + b + 1, nullptr, 10);
            if (n > 65536) {
                fail("stack size out of range in " + e.name);
            }
            e.depotSize = (uint32_t)n;
            continue;
        }
        if (terminated) {
            // code after an unconditional branch without a label is unreachable
            newBlock();
            terminated = false;
        }
        Statement s;
        if (st[0] == '@') {
            size_t sp = st.find_first_of(" \t");
            s.guard = st.substr(1, sp - 1);
            st = trim(st.substr(sp));
        }
        size_t sp = st.find_first_of(" \t\n");
        s.op = st.substr(0, sp);
        if (sp != string::npos) {
            s.args = splitArgs(st.substr(sp));
        }
        if (s.op == "bra" || s.op == "bra.uni") {
            BasicBlock& b = blocks.back();
            targets.back() = s.args[0];
            b.cond = s.guard;
            if (!s.guard.empty()) {
                b.succFalse = (int)blocks.size();
                newBlock();
            } else {
                terminated = true;
            }
        } else if (s.op == "ret" || s.op == "ret.uni") {
            if (!s.guard.empty()) {
                fail("predicated ret");
            }
            blocks.back().ret = true;
            terminated = true;
        } else {
            blocks.back().code.push_back(s);
        }
    }
    if (!terminated && !blocks.back().ret) {
        blocks.back().ret = true;
        blocks.back().succFalse = -1;
    }
    for (size_t i = 0; i < blocks.size(); i++) {
        if (!targets[i].empty()) {
            auto it = labels.find(targets[i]);
            if (it == labels.end()) {
                fail("unknown label " + targets[i]);
            }
            blocks[i].succTrue = it->second;
        }
    }
    e.blocks = std::move(blocks);
}

std::shared_ptr<PtxModule> PtxModule::parse(const string& file, const string& textIn) {
    auto m = std::make_shared<PtxModule>();
    m->file = file;
    // strip comments
    string text;
    text.reserve(textIn.size());
    for (size_t i = 0; i < textIn.size();) {
        if (textIn[i] == '/' && i + 1 < textIn.size() && textIn[i + 1] == '/') {
            while (i < textIn.size() && textIn[i] != '\n') {
                i++;
            }
        } else {
            text += textIn[i++];
        }
    }
    std::map<string, Vec<uint8_t>> semantics;
    std::set<string> typeinfos;
    size_t p = 0;
    auto need = [&](size_t at) {
        if (at == string::npos) {
            fail(file + " is damaged or incomplete");
        }
        return at;
    };
    while (p < text.size()) {
        p = text.find_first_not_of(" \t\r\n", p);
        if (p == string::npos) {
            break;
        }
        if (text.compare(p, 7, ".global") == 0 || text.compare(p, 6, ".const") == 0) {
            size_t q = need(text.find(';', p));
            parseGlobal(*m, text.substr(p, q - p), semantics, typeinfos);
            p = q + 1;
        } else if (text.compare(p, 8, ".visible") == 0 || text.compare(p, 6, ".entry") == 0 || text.compare(p, 5, ".func") == 0) {
            size_t lp = need(text.find('(', p));
            string head = trim(text.substr(p, lp - p));
            PtxEntry e;
            e.name = head.substr(head.find_last_of(" \t") + 1);
            size_t rp = need(text.find(')', lp));
            for (auto& a : splitArgs(text.substr(lp + 1, rp - lp - 1))) {
                std::istringstream is(a);
                is.exceptions(std::ios::badbit);
                string t, type, last;
                while (is >> t) {
                    if (t[0] == '.' && typeSize(t.substr(1))) {
                        type = t.substr(1);
                    }
                    last = t;
                }
                e.params.push_back({last, typeSize(type)});
            }
            size_t lb = need(text.find('{', rp));
            int depth = 0;
            size_t q = lb;
            for (; q < text.size(); q++) {
                if (text[q] == '{') {
                    depth++;
                } else if (text[q] == '}' && --depth == 0) {
                    break;
                }
            }
            need(q < text.size() ? q : string::npos);
            parseBody(e, text.substr(lb + 1, q - lb - 1));
            m->entries[e.name] = std::move(e);
            p = q + 1;
        } else if (text[p] == '.') {
            size_t q = text.find('\n', p);
            if (text.compare(p, 7, ".extern") == 0) {
                q = text.find(';', p);
            }
            p = q == string::npos ? text.size() : q + 1;
        } else {
            size_t q = text.find('\n', p);
            p = q == string::npos ? text.size() : q + 1;
        }
    }
    for (auto& kv : m->syms) {
        Symbol& s = kv.second;
        if (s.kind == SymKind::Internal || s.kind == SymKind::Const) {
            continue;
        }
        s.hasTypeInfo = typeinfos.count(s.name) > 0;
        if (s.kind == SymKind::Buffer && s.hasTypeInfo) {
            s.kind = SymKind::Data;
        }
        auto it = semantics.find(s.name);
        string sem;
        if (it != semantics.end()) {
            for (uint8_t c : it->second) {
                if (c) {
                    sem += (char)c;
                }
            }
        }
        if (sem.empty()) {
            continue;
        }
        if (sem == "rtLaunchIndex") {
            s.kind = SymKind::LaunchIndex;
        } else if (sem == "rtLaunchDim") {
            s.kind = SymKind::LaunchDim;
        } else if (sem == "rtPayload") {
            s.kind = SymKind::Payload;
        } else if (sem == "rtCurrentRay") {
            s.kind = SymKind::CurrentRay;
        } else if (sem == "rtIntersectionDistance") {
            s.kind = SymKind::IsectDist;
        } else if (startsWith(sem, "attribute ")) {
            s.kind = SymKind::Attribute;
            s.attr = sem.substr(10);
        } else {
            fail("unknown semantic " + sem);
        }
    }
    return m;
}

std::shared_ptr<ProgramInfo> ProgramInfo::create(std::shared_ptr<PtxModule> mod, const string& entry) {
    auto p = std::make_shared<ProgramInfo>();
    p->mod = mod;
    auto it = mod->entries.find(entry);
    if (it == mod->entries.end()) {
        // C++ mangled name: _Z<len><name>...
        string mangled = "_Z" + itos((long long)entry.size()) + entry;
        for (auto& kv : mod->entries) {
            if (startsWith(kv.first, mangled.c_str())) {
                it = mod->entries.find(kv.first);
                break;
            }
        }
    }
    if (it == mod->entries.end()) {
        return nullptr;
    }
    p->entry = &it->second;
    std::set<string> used;
    for (auto& b : p->entry->blocks) {
        for (auto& s : b.code) {
            for (auto& a : s.args) {
                string id;
                for (size_t i = 0; i <= a.size(); i++) {
                    char c = i < a.size() ? a[i] : ' ';
                    if (isalnum((unsigned char)c) || c == '_' || c == '$' || c == '%') {
                        id += c;
                    } else {
                        if (!id.empty() && mod->syms.count(id)) {
                            used.insert(id);
                        }
                        id.clear();
                    }
                }
            }
        }
    }
    for (auto& n : used) {
        const Symbol& s = mod->syms[n];
        uint32_t words = 0;
        if (s.kind == SymKind::Buffer) {
            words = kBufferRecordWords;
        } else if (s.kind == SymKind::Data) {
            words = (s.size + 3) / 4;
        } else if (s.kind == SymKind::TexRef) {
            words = 1;
        } else if (s.kind == SymKind::Payload) {
            p->payloadWords = std::max(p->payloadWords, (int)(s.size + 3) / 4);
        }
        if (words) {
            p->slots.push_back({n, s.kind, p->recordWords, words});
            p->recordWords += words;
        }
    }
    return p;
}

// ---------------------------------------------------------------- control flow structuring

struct Node {
    enum Type { Text, If, Block, Loop, Exit, Ret } type;
    string text;                    // Text; condition for If
    int label = -1;                 // Block/Loop/Exit
    Vec<Node> a, b;
};

// Dominator tree based translation of a reducible CFG into structured code
// (N. Ramsey, "Beyond Relooper", ICFP 2022).
struct Structurizer {
    const Vec<BasicBlock>& bb;
    const Vec<string>& code;
    std::function<string(const string&)> condText;
    Vec<Vec<int>> succ, pred, domKids;
    Vec<int> rpo, rpoNum, idom;
    Vec<char> isHeader, isMerge;

    Structurizer(const Vec<BasicBlock>& b, const Vec<string>& c, std::function<string(const string&)> ct) : bb(b), code(c), condText(ct) {
        int n = (int)bb.size();
        succ.resize(n);
        pred.resize(n);
        domKids.resize(n);
        rpoNum.assign(n, -1);
        idom.assign(n, -1);
        isHeader.assign(n, 0);
        isMerge.assign(n, 0);
        for (int i = 0; i < n; i++) {
            if (bb[i].ret) {
                continue;
            }
            if (bb[i].succTrue >= 0) {
                succ[i].push_back(bb[i].succTrue);
            }
            if (bb[i].succFalse >= 0 && (bb[i].succTrue < 0 || !bb[i].cond.empty())) {
                succ[i].push_back(bb[i].succFalse);
            }
        }
        Vec<char> seen(n, 0);
        Vec<int> post;
        Vec<std::pair<int, size_t>> st;
        st.push_back({0, 0});
        seen[0] = 1;
        while (!st.empty()) {
            int x = st.back().first;
            if (st.back().second < succ[x].size()) {
                int y = succ[x][st.back().second++];
                if (!seen[y]) {
                    seen[y] = 1;
                    st.push_back({y, 0});
                }
            } else {
                post.push_back(x);
                st.pop_back();
            }
        }
        rpo.assign(post.rbegin(), post.rend());
        for (size_t i = 0; i < rpo.size(); i++) {
            rpoNum[rpo[i]] = (int)i;
        }
        for (int x : rpo) {
            for (int y : succ[x]) {
                pred[y].push_back(x);
            }
        }
        idom[0] = 0;
        bool changed = true;
        while (changed) {
            changed = false;
            for (int x : rpo) {
                if (x == 0) {
                    continue;
                }
                int d = -1;
                for (int q : pred[x]) {
                    if (idom[q] < 0) {
                        continue;
                    }
                    if (d < 0) {
                        d = q;
                    } else {
                        int a = q;
                        while (a != d) {
                            while (rpoNum[a] > rpoNum[d]) {
                                a = idom[a];
                            }
                            while (rpoNum[d] > rpoNum[a]) {
                                d = idom[d];
                            }
                        }
                    }
                }
                if (idom[x] != d) {
                    idom[x] = d;
                    changed = true;
                }
            }
        }
        for (int x : rpo) {
            int fwd = 0;
            for (int q : pred[x]) {
                if (rpoNum[q] >= rpoNum[x]) {
                    if (!dominates(x, q)) {
                        fail("irreducible control flow");
                    }
                    isHeader[x] = 1;
                } else {
                    fwd++;
                }
            }
            isMerge[x] = fwd >= 2;
            if (x != 0) {
                domKids[idom[x]].push_back(x);
            }
        }
    }

    bool dominates(int a, int b) const {
        while (rpoNum[b] > rpoNum[a]) {
            b = idom[b];
        }
        return a == b;
    }

    Vec<Node> branch(int from, int to) {
        if (rpoNum[to] <= rpoNum[from] || isMerge[to]) {
            Node n{Node::Exit};
            n.label = rpoNum[to] <= rpoNum[from] ? -2 - to : to;    // negative: back edge
            return {n};
        }
        return tree(to);
    }

    Vec<Node> within(int x, const Vec<int>& kids, size_t k) {
        if (k < kids.size()) {
            Node blk{Node::Block};
            blk.label = kids[k];
            blk.a = within(x, kids, k + 1);
            Vec<Node> out;
            out.push_back(std::move(blk));
            for (auto& n : tree(kids[k])) {
                out.push_back(std::move(n));
            }
            return out;
        }
        Vec<Node> out;
        if (!code[x].empty()) {
            Node t{Node::Text};
            t.text = code[x];
            out.push_back(t);
        }
        if (succ[x].empty()) {
            out.push_back(Node{Node::Ret});
        } else if (succ[x].size() == 1 || succ[x][0] == succ[x][1]) {
            for (auto& n : branch(x, succ[x][0])) {
                out.push_back(std::move(n));
            }
        } else {
            Node n{Node::If};
            n.text = condText(bb[x].cond);
            n.a = branch(x, succ[x][0]);
            n.b = branch(x, succ[x][1]);
            out.push_back(std::move(n));
        }
        return out;
    }

    Vec<Node> tree(int x) {
        Vec<int> kids;
        for (int k : domKids[x]) {
            if (isMerge[k]) {
                kids.push_back(k);
            }
        }
        std::sort(kids.begin(), kids.end(), [&](int a, int b) { return rpoNum[a] > rpoNum[b]; });
        Vec<Node> body = within(x, kids, 0);
        if (!isHeader[x]) {
            return body;
        }
        Node l{Node::Loop};
        l.label = -2 - x;
        l.a = std::move(body);
        Vec<Node> out;
        out.push_back(std::move(l));
        return out;
    }

    // ---- emission
    struct Construct {
        int label;
        int after;
        std::set<int> pending;
    };
    std::set<int> wrapped;
    bool again = false;
    bool usesBrk = false;
    Vec<Construct> stack;
    std::map<int, size_t> entryDepth;
    static const int kNone = 0x7fffffff;

    static string brkId(int label) {
        return itos(label < 0 ? -label * 2 + 1 : label * 2 + 2) + "u";
    }

    string exitTo(int y, int next) {
        if (y == next || again) {
            return "";                                  // nothing to do, or this pass is discarded anyway
        }
        if (y >= 0 && !wrapped.count(y) && stack.size() == entryDepth[y]) {
            wrapped.insert(y);
            again = true;
            return "";
        }
        if (stack.empty()) {
            fail("structurizer: unresolved exit");
        }
        Construct& c = stack.back();
        if (c.label == y) {
            return y < 0 ? "continue;\n" : "break;\n";
        }
        if (c.after == y) {
            return "break;\n";
        }
        c.pending.insert(y);
        usesBrk = true;
        return "brk=" + brkId(y) + ";break;\n";
    }

    string emit(const Vec<Node>& l, int next) {
        string o;
        for (size_t i = 0; i < l.size(); i++) {
            const Node& n = l[i];
            bool last = i + 1 == l.size();
            switch (n.type) {
            case Node::Text:
                o += n.text;
                break;
            case Node::Ret:
                o += "return;\n";
                break;
            case Node::Exit:
                o += exitTo(n.label, next);
                break;
            case Node::If: {
                string a = emit(n.a, next);
                string b = emit(n.b, next);
                if (a.empty() && b.empty()) {
                    break;
                }
                if (a.empty()) {
                    o += "if(!(" + n.text + ")){\n" + b + "}\n";
                } else {
                    o += "if(" + n.text + "){\n" + a + "}";
                    o += b.empty() ? "\n" : "else{\n" + b + "}\n";
                }
                break;
            }
            case Node::Block:
            case Node::Loop: {
                bool loop = n.type == Node::Loop;
                int after = loop ? (last ? next : kNone) : n.label;
                if (!loop && !wrapped.count(n.label)) {
                    entryDepth[n.label] = stack.size();
                    o += emit(n.a, n.label);
                    break;
                }
                stack.push_back({n.label, after, {}});
                string body = emit(n.a, n.label);
                Construct c = stack.back();
                stack.pop_back();
                if (loop) {
                    o += "for(;;){\n" + body + "}\n";
                } else {
                    o += "do{\n" + body + "}while(false);\n";
                }
                for (int y : c.pending) {
                    o += "if(brk==" + brkId(y) + "){brk=0u;\n" + exitTo(y, after) + "}\n";
                }
                break;
            }
            }
        }
        return o;
    }

    string run() {
        Vec<Node> t = tree(0);
        string o;
        do {
            again = false;
            usesBrk = false;
            stack.clear();
            entryDepth.clear();
            o = emit(t, kNone);
        } while (again);
        return o;
    }
};

// ---------------------------------------------------------------- instruction translation

struct PtrClass {
    enum K { None, Sp, Local, Sym, Param, Raw } k = None;
    int region = 0;
    string sym;
    bool operator==(const PtrClass& o) const {
        return k == o.k && region == o.region && sym == o.sym;
    }
};

struct FnContext {
    string fn;                      // GLSL function name
    string varBase;                 // GLSL expression: word index of this program's variable record
    int depth = 0;                  // trace depth of this program
    string reportFn;                // for intersection programs
    string rq;                      // ray query variable, for intersection programs
    std::function<string(int rayType)> traceFn;     // returns the name of the trace function
    int rayTypes = 1;
    bool pausable = false;          // ray generation programs, see Translator::pausePoint
};

struct Translator {
    const ProgramInfo& pi;
    const PtxEntry& e;
    const FnContext& cx;
    std::map<string, PtrClass> ptr;
    std::map<string, long long> constVal;       // registers with one constant definition
    std::map<int, int> regions;                 // start -> bytes
    std::set<string> regsUsed;
    std::map<string, uint32_t> slotWord;
    bool writesMemory = false;                  // stores to buffers
    uint32_t stateWords = 0;                    // see pausePoint

    Translator(const ProgramInfo& p, const FnContext& c) : pi(p), e(*p.entry), cx(c) {
        for (auto& s : p.slots) {
            slotWord[s.name] = s.word;
        }
    }

    static bool isReg(const string& a) {
        return !a.empty() && a[0] == '%';
    }

    // 'f' float, 'r' u32, 'd' u64, 'h' u16, 'p' bool, 'F' double
    static char regClass(const string& r) {
        if (startsWith(r, "%SP") || startsWith(r, "%rd")) {
            return 'd';
        }
        if (startsWith(r, "%rs")) {
            return 'h';
        }
        if (startsWith(r, "%fd")) {
            return 'F';
        }
        if (r[1] == 'f') {
            return 'f';
        }
        if (r[1] == 'r') {
            return 'r';
        }
        if (r[1] == 'p') {
            return 'p';
        }
        fail("register " + r);
        return 0;
    }

    string regName(const string& r) {
        regsUsed.insert(r);
        return "R" + r.substr(1);
    }

    // operand as a GLSL expression of class c
    string rd(const string& a, char c) {
        if (isReg(a)) {
            char rc = regClass(a);
            string n = regName(a);
            if (rc == c || (rc == 'h' && c == 'r') || (rc == 'r' && c == 'h')) {
                return n;
            }
            if (rc == 'f' && c == 'r') {
                return "floatBitsToUint(" + n + ")";
            }
            if (rc == 'r' && c == 'f') {
                return "uintBitsToFloat(" + n + ")";
            }
            if (rc == 'd' && c == 'r') {
                return "uint(" + n + ")";
            }
            if ((rc == 'r' || rc == 'h') && c == 'd') {
                return "uint64_t(" + n + ")";
            }
            fail(string("cannot read ") + a + " as " + c);
        }
        if (startsWith(a, "0f")) {
            unsigned long v = strtoul(a.c_str() + 2, nullptr, 16);
            string s = itos((long long)v) + "u";
            return c == 'f' ? "uintBitsToFloat(" + s + ")" : s;
        }
        long long v = strtoll(a.c_str(), nullptr, 0);
        if (c == 'd') {
            return "uint64_t(" + itos((long long)(unsigned long long)v & 0x7fffffffffffffffll) + "ul" + (v < 0 ? "|0x8000000000000000ul" : "") + ")";
        }
        if (c == 'h') {
            return itos(v & 0xffff) + "u";
        }
        if (c == 'f') {
            fail("integer literal as float");
        }
        return itos((long long)(uint32_t)v) + "u";
    }

    string si(const string& a) {
        return "int(" + rd(a, 'r') + ")";
    }

    // assignment of an expression of class c to a register
    string wr(const string& r, const string& x, char c) {
        char rc = regClass(r);
        string n = regName(r);
        if (rc == c || (rc == 'r' && c == 'h')) {
            return n + "=" + x + ";";
        }
        if (rc == 'h' && c == 'r') {
            return n + "=(" + x + ")&0xffffu;";
        }
        if (rc == 'r' && c == 'f') {
            return n + "=floatBitsToUint(" + x + ");";
        }
        if (rc == 'f' && c == 'r') {
            return n + "=uintBitsToFloat(" + x + ");";
        }
        if (rc == 'd' && (c == 'r' || c == 'h')) {
            return n + "=uint64_t(" + x + ");";
        }
        fail("cannot write " + r);
        return "";
    }

    static string stripBrackets(const string& a) {
        return a.size() >= 2 && a[0] == '[' ? trim(a.substr(1, a.size() - 2)) : a;
    }

    static void splitAddr(const string& a, string& base, long long& off) {
        string s = stripBrackets(a);
        size_t p = s.find('+');
        off = 0;
        if (p != string::npos) {
            off = strtoll(s.c_str() + p + 1, nullptr, 10);
            s = trim(s.substr(0, p));
        }
        base = s;
    }

    static Vec<string> vec(const string& a) {
        if (!a.empty() && (a[0] == '{' || a[0] == '(')) {
            return splitArgs(a.substr(1, a.size() - 2));
        }
        return {a};
    }

    PtrClass classOf(const string& a) {
        if (a == "%SP" || a == "%SPL") {
            return {PtrClass::Sp, 0, ""};
        }
        if (isReg(a)) {
            auto it = ptr.find(a);
            return it == ptr.end() ? PtrClass() : it->second;
        }
        if (startsWith(a, "__local_depot")) {
            return {PtrClass::Sp, 0, ""};
        }
        if (pi.mod->syms.count(a)) {
            return {PtrClass::Sym, 0, a};
        }
        return {};
    }

    void analyse() {
        std::map<string, int> defs;
        bool changed = true;
        auto set = [&](const string& r, const PtrClass& c) {
            if (c.k == PtrClass::None || r == "%SP" || r == "%SPL") {
                return;
            }
            PtrClass& o = ptr[r];
            if (o.k == PtrClass::None) {
                o = c;
                changed = true;
            } else if (!(o == c)) {
                fail("register " + r + " points to more than one object");
            }
        };
        while (changed) {
            changed = false;
            for (auto& b : e.blocks) {
                for (auto& s : b.code) {
                    if (s.args.size() < 2 || !isReg(s.args[0]) || regClass(s.args[0]) != 'd') {
                        continue;
                    }
                    if (startsWith(s.op, "mov.") || startsWith(s.op, "cvta.")) {
                        set(s.args[0], classOf(s.args[1]));
                    } else if (startsWith(s.op, "add.") || startsWith(s.op, "sub.")) {
                        PtrClass c = classOf(s.args[1]);
                        PtrClass c2 = classOf(s.args[2]);
                        if (c.k == PtrClass::None) {
                            c = c2;
                        }
                        if (c.k == PtrClass::Sp) {
                            if (isReg(s.args[2])) {
                                fail("dynamic stack address");
                            }
                            c.k = PtrClass::Local;
                            c.region = atoi(s.args[2].c_str());
                            regions[c.region] = 0;
                        }
                        set(s.args[0], c);
                    } else if (startsWith(s.op, "selp.")) {
                        if (classOf(s.args[1]).k != PtrClass::None || classOf(s.args[2]).k != PtrClass::None) {
                            fail("selp on pointer");
                        }
                    }
                }
            }
        }
        for (auto& b : e.blocks) {
            for (auto& s : b.code) {
                for (auto& a : s.args) {
                    if (startsWith(a, "[%SP") || a == "%SP") {
                        string base;
                        long long off;
                        splitAddr(a, base, off);
                        regions[(int)off] = 0;
                    }
                }
                if (!s.args.empty() && isReg(s.args[0])) {
                    defs[s.args[0]]++;
                    if (startsWith(s.op, "mov.") && !isReg(s.args[1]) && (isdigit((unsigned char)s.args[1][0]) || s.args[1][0] == '-') && !startsWith(s.args[1], "0f")) {
                        constVal[s.args[0]] = atoll(s.args[1].c_str());
                    }
                }
            }
        }
        for (auto& d : defs) {
            if (d.second > 1) {
                constVal.erase(d.first);
            }
        }
        int end = (int)e.depotSize;
        for (auto it = regions.rbegin(); it != regions.rend(); ++it) {
            it->second = end - it->first;
            end = it->first;
        }
    }

    string region(int start) {
        return "L" + itos(start);
    }

    // GLSL lvalue/rvalue for the 32-bit word at address (sym or pointer) + byte offset; returns false if raw memory
    bool wordRef(const string& base, long long off, string& out, bool& writable) {
        PtrClass c = classOf(base);
        string dyn = isReg(base) && base != "%SP" ? "+int(" + regName(base) + ">>2)" : "";
        if (off & 3) {
            fail("unaligned variable access");
        }
        string w = itos(off / 4) + dyn;
        writable = true;
        if (c.k == PtrClass::Sp) {
            int r = (int)off;
            out = region(r) + "[0]";
            return true;
        }
        if (c.k == PtrClass::Local) {
            out = region(c.region) + "[" + w + "]";
            return true;
        }
        if (c.k != PtrClass::Sym) {
            return false;
        }
        const Symbol& s = pi.mod->syms.at(c.sym);
        switch (s.kind) {
        case SymKind::Data:
        case SymKind::TexRef:
        case SymKind::Buffer:
            out = "V.v[" + cx.varBase + "+" + itos(slotWord.at(c.sym)) + "u+uint(" + w + ")]";
            writable = false;
            break;
        case SymKind::Attribute:
            out = "A_" + s.attr + "[" + w + "]";
            break;
        case SymKind::Payload:
            out = "prd[" + w + "]";
            break;
        case SymKind::LaunchIndex:
            out = "launchIdx[" + w + "]";
            writable = false;
            break;
        case SymKind::LaunchDim:
            out = "launchDim[" + w + "]";
            writable = false;
            break;
        case SymKind::CurrentRay:
            out = "curRay[" + w + "]";
            writable = false;
            break;
        case SymKind::IsectDist:
            out = "floatBitsToUint(curT)";
            writable = false;
            break;
        case SymKind::Const:
            out = "C_" + s.name.substr(s.name.find_first_not_of("_$")) + "[" + w + "]";
            writable = false;
            break;
        case SymKind::Internal:
            out = "0u";
            writable = false;
            break;
        }
        return true;
    }

    string load(const Statement& s) {
        Vec<string> d = splitDots(s.op);
        int n = 1;
        for (auto& x : d) {
            if (x == "v2") {
                n = 2;
            } else if (x == "v4") {
                n = 4;
            }
        }
        string type = d.back();
        int sz = typeSize(type);
        string base;
        long long off;
        splitAddr(s.args[1], base, off);
        Vec<string> dst = vec(s.args[0]);
        if ((int)dst.size() != n) {
            fail("load width");
        }
        string o;
        if (d[1] == "param") {
            for (size_t i = 0; i < e.params.size(); i++) {
                if (e.params[i].first == base) {
                    return wr(dst[0], "P" + itos((long long)i), e.params[i].second == 8 ? 'd' : 'r');
                }
            }
            fail("param " + base);
        }
        for (int i = 0; i < n; i++) {
            long long at = off + (long long)i * sz;
            string w;
            bool wrt;
            if (wordRef(base, at & ~3ll, w, wrt)) {
                if (sz == 4) {
                    o += wr(dst[i], w, 'r');
                } else if (sz == 8) {
                    string hi;
                    wordRef(base, at + 4, hi, wrt);
                    o += wr(dst[i], "packUint2x32(uvec2(" + w + "," + hi + "))", 'd');
                } else {
                    string sh = itos((at & 3) * 8);
                    o += wr(dst[i], "(" + w + ">>" + sh + ")&" + (sz == 2 ? "0xffffu" : "0xffu"), 'h');
                }
                continue;
            }
            string ad = regName(base) + (at ? (at > 0 ? "+" + itos(at) + "ul" : "-" + itos(-at) + "ul") : "");
            if (sz == 4) {
                string x = "M32(" + ad + ").v";
                if (type == "s32" && regClass(dst[i]) == 'd') {
                    o += wr(dst[i], "uint64_t(int64_t(int(" + x + ")))", 'd');
                } else {
                    o += wr(dst[i], x, 'r');
                }
            } else if (sz == 8) {
                o += wr(dst[i], "packUint2x32(M64(" + ad + ").v)", 'd');
            } else if (sz == 2) {
                o += wr(dst[i], "uint(M16(" + ad + ").v)", 'h');
            } else {
                o += wr(dst[i], "uint(M8(" + ad + ").v)", 'h');
            }
        }
        return o;
    }

    string store(const Statement& s) {
        Vec<string> d = splitDots(s.op);
        int n = 1;
        for (auto& x : d) {
            if (x == "v2") {
                n = 2;
            } else if (x == "v4") {
                n = 4;
            }
        }
        string type = d.back();
        if (d[1] == "param" || type == "f64") {
            return "";                                  // only used by debug printing
        }
        int sz = typeSize(type);
        string base;
        long long off;
        splitAddr(s.args[0], base, off);
        Vec<string> src = vec(s.args[1]);
        string o;
        for (int i = 0; i < n; i++) {
            long long at = off + (long long)i * sz;
            string w;
            bool wrt;
            if (wordRef(base, at & ~3ll, w, wrt)) {
                if (!wrt) {
                    fail("store to read-only variable " + base);
                }
                if (sz == 8) {
                    string hi;
                    wordRef(base, at + 4, hi, wrt);
                    string x = rd(src[i], 'd');
                    o += w + "=uint(" + x + ");" + hi + "=uint((" + x + ")>>32);";
                } else if (sz == 4) {
                    o += w + "=" + rd(src[i], 'r') + ";";
                } else {
                    fail("sub-word variable store");
                }
                continue;
            }
            writesMemory = true;
            string ad = regName(base) + (at ? (at > 0 ? "+" + itos(at) + "ul" : "-" + itos(-at) + "ul") : "");
            if (sz == 4) {
                o += "M32(" + ad + ").v=" + rd(src[i], 'r') + ";";
            } else if (sz == 8) {
                o += "M64(" + ad + ").v=unpackUint2x32(" + rd(src[i], 'd') + ");";
            } else if (sz == 2) {
                o += "M16(" + ad + ").v=uint16_t(" + rd(src[i], 'h') + ");";
            } else {
                o += "M8(" + ad + ").v=uint8_t(" + rd(src[i], 'h') + ");";
            }
        }
        return o;
    }

    string call(const Statement& s) {
        Vec<string> ret;
        size_t k = 0;
        if (!s.args.empty() && s.args[0][0] == '(') {
            ret = vec(s.args[0]);
            k = 1;
        }
        string f = s.args[k];
        Vec<string> a;
        if (k + 1 < s.args.size()) {
            a = vec(s.args[k + 1]);
        }
        auto tex4 = [&](const string& x) {
            string o = "{vec4 q=" + x + ";";
            const char* c = "xyzw";
            for (int i = 0; i < 4; i++) {
                o += wr(ret[i], string("q.") + c[i], 'f');
            }
            return o + "}";
        };
        if (f == "_rt_buffer_get_64") {
            PtrClass c = classOf(a[0]);
            if (c.k != PtrClass::Sym || !slotWord.count(c.sym)) {
                fail("buffer reference");
            }
            string rec = cx.varBase + "+" + itos(slotWord[c.sym]) + "u";
            string es = rd(a[2], 'r');
            return wr(ret[0], "bufGet(" + rec + "," + es + "," + rd(a[3], 'd') + "," + rd(a[4], 'd') + "," + rd(a[5], 'd') + ")", 'd');
        }
        if (f == "_rt_buffer_get_id_64") {
            return wr(ret[0], "bufGetId(" + rd(a[0], 'r') + "," + rd(a[2], 'r') + "," + rd(a[3], 'd') + "," + rd(a[4], 'd') + "," + rd(a[5], 'd') + ")", 'd');
        }
        if (f == "_rt_buffer_get_size_64" || f == "_rt_buffer_get_id_size_64") {
            string x;
            if (f == "_rt_buffer_get_size_64") {
                PtrClass c = classOf(a[0]);
                if (c.k != PtrClass::Sym || !slotWord.count(c.sym)) {
                    fail("buffer reference");
                }
                string rec = cx.varBase + "+" + itos(slotWord[c.sym]);
                x = "uvec3(V.v[" + rec + "u+2u],V.v[" + rec + "u+3u],V.v[" + rec + "u+4u])";
            } else {
                x = "bufSizeId(" + rd(a[0], 'r') + ")";
            }
            string o = "{uvec3 q=" + x + ";";
            const char* c = "xyz";
            for (int i = 0; i < 3; i++) {
                o += wr(ret[i], string("q.") + c[i], 'r');
            }
            return o + wr(ret[3], "1u", 'r') + "}";
        }
        if (f == "_rt_texture_get_f_id" || f == "_rt_texture_get_base_id" || f == "_rt_texture_get_level_id" || f == "_rt_texture_get_u_id") {
            auto it = constVal.find(a[1]);
            long long dim = it == constVal.end() ? (isReg(a[1]) ? -1 : atoll(a[1].c_str())) : it->second;
            string id = rd(a[0], 'r');
            string x = rd(a[2], 'f'), y = rd(a[3], 'f'), z = rd(a[4], 'f');
            string lod = f == "_rt_texture_get_level_id" ? rd(a[6], 'f') : "0.0";
            if (f == "_rt_texture_get_u_id") {
                if (dim != 2) {
                    fail("integer texture dimensionality");
                }
                string o = "{uvec4 q=texU(" + id + ",vec2(" + x + "," + y + "));";
                const char* c = "xyzw";
                for (int i = 0; i < 4; i++) {
                    o += wr(ret[i], string("q.") + c[i], 'r');
                }
                return o + "}";
            }
            if (dim == 2) {
                return tex4("tex2(" + id + ",vec2(" + x + "," + y + ")," + lod + ")");
            }
            if (dim == 6) {
                return tex4("texC(" + id + ",vec3(" + x + "," + y + "," + z + ")," + lod + ")");
            }
            fail("texture dimensionality " + itos(dim));
        }
        if (f == "_rt_get_triangle_barycentrics") {
            return wr(ret[0], "bary.x", 'f') + wr(ret[1], "bary.y", 'f');
        }
        if (f == "_rt_transform_tuple") {
            // The host API surface in use has no transform nodes, so every transform is the identity.
            string o;
            for (int i = 0; i < 4; i++) {
                o += wr(ret[i], rd(a[i + 1], 'f'), 'f');
            }
            return o;
        }
        if (f == "_rt_ignore_intersection") {
            return "ahr=1u;return;";
        }
        if (f == "_rt_terminate_ray") {
            return "ahr=2u;return;";
        }
        if (f == "_rt_potential_intersection") {
            if (cx.rq.empty()) {
                fail("intersection intrinsic outside an intersection program");
            }
            string t = rd(a[0], 'f');
            return wr(ret[0], "potential_" + cx.rq + "(" + t + ")", 'r');
        }
        if (f == "_rt_report_intersection") {
            return wr(ret[0], cx.reportFn + "(" + rd(a[0], 'r') + ")", 'r');
        }
        if (f == "_rt_print_active") {
            return wr(ret[0], "0u", 'r');
        }
        if (f == "_rt_get_exception_code") {
            return wr(ret[0], "0u", 'r');
        }
        if (f == "vprintf") {
            return "";
        }
        if (f == "_rt_trace_64") {
            string base = a[10];
            PtrClass c = classOf(base);
            int reg;
            if (c.k == PtrClass::Local) {
                reg = c.region;
            } else if (c.k == PtrClass::Sp) {
                reg = 0;
            } else {
                fail("ray payload is not on the stack");
            }
            auto sz = constVal.find(a[11]);
            if (sz == constVal.end()) {
                fail("payload size is not constant");
            }
            int words = (int)(sz->second + 3) / 4;
            string o = "{";
            for (int i = 0; i < words; i++) {
                o += "prd[" + itos(i) + "]=" + region(reg) + "[" + itos(i) + "];";
            }
            string args = "(vec3(" + rd(a[1], 'f') + "," + rd(a[2], 'f') + "," + rd(a[3], 'f') + "),vec3(" + rd(a[4], 'f') + "," + rd(a[5], 'f') + "," + rd(a[6], 'f') + ")," + rd(a[8], 'f') + "," + rd(a[9], 'f') + ");";
            auto rt = constVal.find(a[7]);
            if (rt != constVal.end()) {
                o += cx.traceFn((int)rt->second) + args;
            } else {
                for (int i = 0; i < cx.rayTypes; i++) {
                    o += (i ? "else if(" : "if(") + rd(a[7], 'r') + "==" + itos(i) + "u){" + cx.traceFn(i) + args + "}";
                }
            }
            for (int i = 0; i < words; i++) {
                o += region(reg) + "[" + itos(i) + "]=prd[" + itos(i) + "];";
            }
            return o + "}";
        }
        fail("unknown call " + f);
        return "";
    }

    string alu(const Statement& s) {
        Vec<string> d = splitDots(s.op);
        const string& op = d[0];
        const string& t = d.back();
        const Vec<string>& a = s.args;
        bool f32 = t == "f32";
        bool is64 = typeSize(t) == 8;
        bool is16 = typeSize(t) == 2;
        char c = f32 ? 'f' : is64 ? 'd' : is16 ? 'h' : 'r';
        auto bin = [&](const char* o) {
            return wr(a[0], rd(a[1], c) + o + rd(a[2], c), is16 ? 'r' : c);
        };
        if (t == "f64") {
            return "";                                  // debug printing only
        }
        if (op == "mov") {
            if (t == "pred") {
                return wr(a[0], isReg(a[1]) ? rd(a[1], 'p') : (a[1] == "0" ? "false" : "true"), 'p');
            }
            if (c == 'd') {
                PtrClass k = classOf(a[1]);
                if (k.k != PtrClass::None && !isReg(a[1])) {
                    return a[0] == "%SP" || a[0] == "%SPL" ? "" : wr(a[0], "0ul", 'd');
                }
            }
            return wr(a[0], rd(a[1], c), c);
        }
        if (op == "cvta") {
            if (a[0] == "%SP" || a[0] == "%SPL") {
                return "";
            }
            if (classOf(a[1]).k == PtrClass::Sp || !isReg(a[1])) {
                return wr(a[0], "0ul", 'd');
            }
            return wr(a[0], rd(a[1], 'd'), 'd');
        }
        if (op == "add" || op == "sub") {
            if (is64 && (a[1] == "%SP" || a[1] == "%SPL")) {
                return wr(a[0], "0ul", 'd');            // start of its own stack region
            }
            return bin(op == "add" ? "+" : "-");
        }
        if (op == "mul") {
            if (f32) {
                return bin("*");
            }
            if (d[1] == "lo") {
                return bin("*");
            }
            if (d[1] == "hi") {
                return "{uint hi,lo;umulExtended(" + rd(a[1], 'r') + "," + rd(a[2], 'r') + ",hi,lo);" + wr(a[0], "hi", 'r') + "}";
            }
            if (d[1] == "wide") {
                if (t == "s32") {
                    return wr(a[0], "uint64_t(int64_t(" + si(a[1]) + ")*int64_t(" + si(a[2]) + "))", 'd');
                }
                if (t == "u32") {
                    return wr(a[0], "uint64_t(" + rd(a[1], 'r') + ")*uint64_t(" + rd(a[2], 'r') + ")", 'd');
                }
            }
        }
        if (op == "mad" && s.op == "mad.lo.cc.u32") {
            return "{uint64_t q=uint64_t(" + rd(a[1], 'r') + ")*uint64_t(" + rd(a[2], 'r') + ");q=(q&0xfffffffful)+uint64_t(" + rd(a[3], 'r') + ");carry=uint(q>>32);" + wr(a[0], "uint(q)", 'r') + "}";
        }
        if (op == "madc" && s.op == "madc.hi.u32") {
            return "{uint hi,lo;umulExtended(" + rd(a[1], 'r') + "," + rd(a[2], 'r') + ",hi,lo);" + wr(a[0], "hi+" + rd(a[3], 'r') + "+carry", 'r') + "}";
        }
        if (op == "mad" && d[1] == "lo") {
            return wr(a[0], rd(a[1], c) + "*" + rd(a[2], c) + "+" + rd(a[3], c), c);
        }
        if (op == "fma" || op == "mad") {
            return wr(a[0], "fma(" + rd(a[1], 'f') + "," + rd(a[2], 'f') + "," + rd(a[3], 'f') + ")", 'f');
        }
        if (op == "div" && f32) {
            return bin("/");
        }
        if (op == "rcp") {
            return wr(a[0], "1.0/" + rd(a[1], 'f'), 'f');
        }
        if (op == "sqrt") {
            return wr(a[0], "sqrt(" + rd(a[1], 'f') + ")", 'f');
        }
        if (op == "ex2") {
            return wr(a[0], "exp2(" + rd(a[1], 'f') + ")", 'f');
        }
        if (op == "neg") {
            return f32 ? wr(a[0], "-(" + rd(a[1], 'f') + ")", 'f') : wr(a[0], "uint(-" + si(a[1]) + ")", 'r');
        }
        if (op == "abs") {
            return f32 ? wr(a[0], "abs(" + rd(a[1], 'f') + ")", 'f') : wr(a[0], "uint(abs(" + si(a[1]) + "))", 'r');
        }
        if (op == "min" || op == "max") {
            if (f32) {
                // PTX returns the non-NaN operand, which is what NMin/NMax guarantee
                return wr(a[0], string(op == "min" ? "nmin(" : "nmax(") + rd(a[1], 'f') + "," + rd(a[2], 'f') + ")", 'f');
            }
            if (t == "s32") {
                return wr(a[0], "uint(" + op + "(" + si(a[1]) + "," + si(a[2]) + "))", 'r');
            }
            return wr(a[0], op + "(" + rd(a[1], c) + "," + rd(a[2], c) + ")", c);
        }
        if (op == "selp") {
            return wr(a[0], rd(a[3], 'p') + "?" + rd(a[1], c) + ":" + rd(a[2], c), c);
        }
        if (op == "and" || op == "or" || op == "xor") {
            const char* o = op == "and" ? "&" : op == "or" ? "|" : "^";
            if (t == "pred") {
                return wr(a[0], rd(a[1], 'p') + (op == "and" ? "&&" : op == "or" ? "||" : "!=") + rd(a[2], 'p'), 'p');
            }
            return bin(o);
        }
        if (op == "not") {
            return t == "pred" ? wr(a[0], "!" + rd(a[1], 'p'), 'p') : wr(a[0], "~" + rd(a[1], c), is16 ? 'r' : c);
        }
        if (op == "shl" || op == "shr") {
            string x = op == "shr" && t[0] == 's' ? (is64 ? "int64_t(" + rd(a[1], 'd') + ")" : si(a[1])) : rd(a[1], c);
            int bits = is64 ? 64 : 32;
            const char* o = op == "shl" ? "<<" : ">>";
            string r;
            if (!isReg(a[2])) {
                int n = atoi(a[2].c_str());
                r = n >= bits ? "0u" : x + o + itos(n);
            } else {
                string n = rd(a[2], 'r');
                r = "(" + n + "<" + itos(bits) + "u?" + x + o + n + (is64 ? ":0ul)" : t[0] == 's' ? ":0)" : ":0u)");
            }
            if (t[0] == 's') {
                r = (is64 ? "uint64_t(" : "uint(") + r + ")";
            }
            return wr(a[0], r, c);
        }
        if (op == "clz") {
            return wr(a[0], "uint(31-findMSB(" + rd(a[1], 'r') + "))", 'r');
        }
        if (op == "bfe") {
            return wr(a[0], "bitfieldExtract(" + rd(a[1], 'r') + "," + si(a[2]) + "," + si(a[3]) + ")", 'r');
        }
        if (op == "setp") {
            string cmp = d[1];
            string x, y;
            if (f32) {
                x = rd(a[1], 'f');
                y = rd(a[2], 'f');
                static const std::map<string, string> neg = {{"neu", "=="}, {"geu", "<"}, {"gtu", "<="}, {"leu", ">"}, {"ltu", ">="}};
                auto it = neg.find(cmp);
                if (it != neg.end()) {
                    return wr(a[0], "!(" + x + it->second + y + ")", 'p');
                }
                if (cmp == "equ") {
                    return wr(a[0], "(" + x + "==" + y + "||isnan(" + x + ")||isnan(" + y + "))", 'p');
                }
                if (cmp == "ne") {
                    return wr(a[0], "(" + x + "<" + y + "||" + x + ">" + y + ")", 'p');
                }
            } else if (t == "s32") {
                x = si(a[1]);
                y = si(a[2]);
            } else {
                if (t == "s64" && cmp != "eq" && cmp != "ne") {
                    fail("signed 64-bit compare");
                }
                if (t == "s16" && cmp != "eq" && cmp != "ne") {
                    fail("signed 16-bit compare");
                }
                x = rd(a[1], c);
                y = rd(a[2], c);
            }
            static const std::map<string, string> ops = {{"eq", "=="}, {"ne", "!="}, {"lt", "<"}, {"le", "<="}, {"gt", ">"}, {"ge", ">="}};
            auto it = ops.find(cmp);
            if (it == ops.end()) {
                fail("compare " + cmp);
            }
            return wr(a[0], "(" + x + it->second + y + ")", 'p');
        }
        if (op == "cvt") {
            const string& to = d[d.size() - 2];
            string mode = d[1];
            if (to == "f64") {
                return "";
            }
            if (to == "f16") {
                return wr(a[0], "packHalf2x16(vec2(" + rd(a[1], 'f') + ",0.0))", 'r');
            }
            if (t == "f16") {
                return wr(a[0], "unpackHalf2x16(" + rd(a[1], 'r') + ").x", 'f');
            }
            if (to == "f32" && f32) {
                string x = rd(a[1], 'f');
                if (mode == "rzi") {
                    return wr(a[0], "trunc(" + x + ")", 'f');
                }
                if (mode == "rmi") {
                    return wr(a[0], "floor(" + x + ")", 'f');
                }
                if (mode == "rpi") {
                    return wr(a[0], "ceil(" + x + ")", 'f');
                }
                if (mode == "sat") {
                    return wr(a[0], "nmin(nmax(" + x + ",0.0),1.0)", 'f');
                }
                fail("cvt mode " + s.op);
            }
            if (to == "f32") {
                if (t == "s32") {
                    return wr(a[0], "float(" + si(a[1]) + ")", 'f');
                }
                return wr(a[0], "float(" + rd(a[1], c) + ")", 'f');
            }
            if (f32) {
                string x = rd(a[1], 'f');
                if (mode == "rni") {
                    x = "roundEven(" + x + ")";
                } else if (mode != "rzi") {
                    fail("cvt mode " + s.op);
                }
                if (to == "u32") {
                    return wr(a[0], "f2u(" + x + ")", 'r');
                }
                if (to == "s32") {
                    return wr(a[0], "f2i(" + x + ")", 'r');
                }
            } else if (to == "s64" && t == "s32") {
                return wr(a[0], "uint64_t(int64_t(" + si(a[1]) + "))", 'd');
            } else if (to == "u64" && (t == "u32" || t == "u16")) {
                return wr(a[0], "uint64_t(" + rd(a[1], 'r') + ")", 'd');
            } else if (to == "u32" && t == "u64") {
                return wr(a[0], "uint(" + rd(a[1], 'd') + ")", 'r');
            } else if (to == "u32" && t == "u16") {
                return wr(a[0], rd(a[1], 'h') + "&0xffffu", 'r');
            } else if (to == "u16" && t == "u32") {
                return wr(a[0], "(" + rd(a[1], 'r') + ")&0xffffu", 'h');
            }
        }
        if (op == "tex" && s.op == "tex.2d.v4.f32.f32") {
            Vec<string> q = splitArgs(stripBrackets(a[1]));
            Vec<string> uv = vec(q[1]);
            Vec<string> ret = vec(a[0]);
            string o = "{vec4 q=tex2(V.v[" + cx.varBase + "+" + itos(slotWord.at(q[0])) + "u],vec2(" + rd(uv[0], 'f') + "," + rd(uv[1], 'f') + "),0.0);";
            const char* cc = "xyzw";
            for (int i = 0; i < 4; i++) {
                o += wr(ret[i], string("q.") + cc[i], 'f');
            }
            return o + "}";
        }
        fail("unsupported instruction " + s.op);
        return "";
    }

    // registers in an operand such as %r1, [%rd2+4], {%f1,%f2} or %p1|%p2
    static void registers(const string& a, std::set<string>& out) {
        for (size_t i = a.find('%'); i != string::npos; i = a.find('%', i + 1)) {
            size_t n = i + 1;
            while (n < a.size() && (isalnum((unsigned char)a[n]) || a[n] == '_')) {
                n++;
            }
            out.insert(a.substr(i, n - i));
        }
    }

    // A launch with many samples per pixel can take longer than one piece of GPU work may last. Fewer pixels at a time
    // do not help: one pixel takes as long as thousands side by side. So the program can stop between two samples. It
    // then stores what it needs to go on, and the next dispatch starts it again: everything before the loop runs once
    // more with the same result, and at the loop the stored values replace those of the first sample.
    void pausePoint(const Structurizer& st, const Vec<char>& writes, Vec<string>& code) {
        size_t n = e.blocks.size();
        auto reach = [&](int from, int without, bool back) {
            Vec<char> seen(n, 0);
            Vec<int> todo;
            todo.push_back(from);
            while (!todo.empty()) {
                int x = todo.back();
                todo.pop_back();
                for (int y : back ? st.pred[x] : st.succ[x]) {
                    if (!seen[y] && y != without) {
                        seen[y] = 1;
                        todo.push_back(y);
                    }
                }
            }
            return seen;                                // without the start, unless a loop leads back to it
        };
        // the innermost loop that contains every trace that is in a loop
        Vec<int> traces;
        for (size_t i = 0; i < n; i++) {
            for (auto& s : e.blocks[i].code) {
                for (auto& a : s.args) {
                    if (a == "_rt_trace_64" && st.rpoNum[i] >= 0 && reach((int)i, -1, false)[i]) {
                        traces.push_back((int)i);
                    }
                }
            }
        }
        if (traces.empty()) {
            return;
        }
        int head = -1;
        for (int h : st.rpo) {
            if (!st.isHeader[h]) {
                continue;
            }
            // the loop: blocks that lead to a jump back to its start without passing the start
            Vec<char> in(n, 0);
            in[h] = 1;
            for (int q : st.pred[h]) {
                if (q != h && st.dominates(h, q)) {
                    Vec<char> r = reach(q, h, true);
                    in[q] = 1;
                    for (size_t i = 0; i < n; i++) {
                        in[i] |= r[i];
                    }
                }
            }
            bool all = true;
            for (int t : traces) {
                all = all && in[t];
            }
            if (all) {
                head = h;                               // inner loops come later in this order
            }
        }
        if (head < 0) {
            return;
        }
        Vec<char> after = reach(head, -1, false), before = reach(head, -1, true), first = reach(0, head, false);
        first[0] = 1;
        for (size_t i = 0; i < n; i++) {
            if (writes[i] && before[i] && (after[i] || first[i])) {
                return;                                 // would be written twice, or be read by other pixels
            }
        }
        // values that are read after the start of the loop before they are set again
        Vec<std::set<string>> use(n), def(n), live(n);
        std::set<string> changed;
        for (size_t i = 0; i < n; i++) {
            const BasicBlock& b = e.blocks[i];
            auto read = [&](const string& a) {
                std::set<string> r;
                registers(a, r);
                for (auto& x : r) {
                    if (!def[i].count(x)) {
                        use[i].insert(x);
                    }
                }
            };
            for (auto& s : b.code) {
                bool store = startsWith(s.op, "st."), call = startsWith(s.op, "call");
                bool result = !s.args.empty() && !store && (!call || s.args[0][0] == '(');
                read(s.guard);
                for (size_t k = result ? 1 : 0; k < s.args.size(); k++) {
                    read(s.args[k]);
                }
                if (result) {
                    std::set<string> r;
                    registers(s.args[0], r);
                    for (auto& x : r) {
                        if (s.guard.empty()) {
                            def[i].insert(x);
                        } else if (!def[i].count(x)) {
                            use[i].insert(x);           // keeps its old value if the guard is false
                        }
                        if (before[i] && after[i]) {
                            changed.insert(x);
                        }
                    }
                }
            }
            read(b.cond);
        }
        for (bool more = true; more;) {
            more = false;
            for (size_t k = st.rpo.size(); k-- > 0;) {
                int i = st.rpo[k];
                size_t old = live[i].size();
                live[i].insert(use[i].begin(), use[i].end());
                for (int y : st.succ[i]) {
                    for (auto& x : live[y]) {
                        if (!def[i].count(x)) {
                            live[i].insert(x);
                        }
                    }
                }
                more |= live[i].size() != old;
            }
        }
        string save, load;
        uint32_t w = 1;                                 // word 0 tells whether the pixel is finished
        for (auto& r : live[head]) {
            if (!changed.count(r) || !regsUsed.count(r)) {
                continue;
            }
            string v = "R" + r.substr(1), at = "STATE(" + itos(w) + "u)";
            switch (regClass(r)) {
            case 'f':
                save += at + "=floatBitsToUint(" + v + ");";
                load += v + "=uintBitsToFloat(" + at + ");";
                break;
            case 'p':
                save += at + "=" + v + "?1u:0u;";
                load += v + "=" + at + "!=0u;";
                break;
            case 'd': {
                string hi = "STATE(" + itos(++w) + "u)";
                save += at + "=uint(" + v + ");" + hi + "=uint(" + v + ">>32);";
                load += v + "=packUint2x32(uvec2(" + at + "," + hi + "));";
                break;
            }
            default:
                save += at + "=" + v + ";";
                load += v + "=" + at + ";";
            }
            w++;
        }
        for (auto& r : regions) {
            for (int i = 0; i < (r.second + 3) / 4; i++) {
                string v = region(r.first) + "[" + itos(i) + "]", at = "STATE(" + itos(w++) + "u)";
                save += at + "=" + v + ";";
                load += v + "=" + at + ";";
            }
        }
        code[head] = "if(resume){resume=false;" + load + "}else if(samplesLeft==0u){" + save + "paused=true;return;}\nsamplesLeft--;\n" + code[head];
        stateWords = w;
    }

    string translate() {
        analyse();
        Vec<string> code;
        Vec<char> writes;                               // blocks that store to buffers
        bool any = false;
        for (auto& b : e.blocks) {
            writesMemory = false;
            string o;
            for (auto& s : b.code) {
                string x;
                if (startsWith(s.op, "ld.") || s.op == "ld") {
                    x = load(s);
                } else if (startsWith(s.op, "st.")) {
                    x = store(s);
                } else if (startsWith(s.op, "call")) {
                    x = call(s);
                } else {
                    x = alu(s);
                }
                if (x.empty()) {
                    continue;
                }
                if (!s.guard.empty()) {
                    x = "if(" + cond(s.guard) + "){" + x + "}";
                }
                o += x + "\n";
            }
            code.push_back(o);
            writes.push_back(writesMemory);
            any |= writesMemory;
        }
        writesMemory = any;
        Structurizer st(e.blocks, code, [&](const string& g) { return cond(g); });
        if (cx.pausable) {
            pausePoint(st, writes, code);
        }
        string body = st.run();
        string o = "void " + cx.fn + "(";
        for (size_t i = 0; i < e.params.size(); i++) {
            o += (i ? "," : "") + string(e.params[i].second == 8 ? "uint64_t P" : "uint P") + itos((long long)i);
        }
        o += "){\n";
        std::map<char, string> decl;
        for (auto& r : regsUsed) {
            string& l = decl[regClass(r)];
            l += (l.empty() ? "" : ",") + ("R" + r.substr(1));
        }
        static const std::map<char, const char*> tn = {{'f', "float"}, {'r', "uint"}, {'h', "uint"}, {'d', "uint64_t"}, {'p', "bool"}};
        for (auto& kv : decl) {
            o += string(tn.at(kv.first)) + " " + kv.second + ";\n";
        }
        for (auto& r : regions) {
            if (r.second > 0) {
                o += "uint " + region(r.first) + "[" + itos((r.second + 3) / 4) + "];\n";
            }
        }
        if (body.find("carry") != string::npos) {
            o += "uint carry=0u;\n";
        }
        if (st.usesBrk) {
            o += "uint brk=0u;\n";
        }
        return o + body + "}\n";
    }

    string cond(const string& g) {
        return g[0] == '!' ? "!" + rd(g.substr(1), 'p') : rd(g, 'p');
    }
};

// ---------------------------------------------------------------- linking

static const char* kPrelude = R"(
layout(local_size_x=8,local_size_y=8) in;
layout(buffer_reference,scalar,buffer_reference_align=4) buffer M32{uint v;};
layout(buffer_reference,scalar,buffer_reference_align=4) buffer M64{uvec2 v;};
layout(buffer_reference,scalar,buffer_reference_align=2) buffer M16{uint16_t v;};
layout(buffer_reference,scalar,buffer_reference_align=1) buffer M8{uint8_t v;};
layout(set=0,binding=0,std430) readonly buffer VB{uint v[];} V;
layout(push_constant) uniform PC{uvec2 origin;uvec2 dim;uint extra;uint more;uint64_t state;uint samples;uint stride;uint rows;} pc;
spirv_instruction(set="GLSL.std.450",id=79) float nmin(float a,float b);
spirv_instruction(set="GLSL.std.450",id=80) float nmax(float a,float b);
uint f2u(float x){return x>0.0?(x>=4294967040.0?4294967295u:uint(x)):0u;}
uint f2i(float x){return x>=2147483648.0?0x7fffffffu:(x<=-2147483648.0?0x80000000u:(x==x?uint(int(x)):0u));}
uint64_t at(uint lo){return packUint2x32(uvec2(V.v[lo],V.v[lo+1u]));}
uint64_t bufGet(uint r,uint es,uint64_t x,uint64_t y,uint64_t z){
uint w=V.v[r+2u],h=V.v[r+3u],d=V.v[r+4u];
if(x>=uint64_t(w)||y>=uint64_t(h)||z>=uint64_t(d)){return at(0u);}
return at(r)+uint64_t(es)*(x+uint64_t(w)*(y+uint64_t(h)*z));}
)";

// one word per pixel after the other, so that neighbours read and write next to each other
static const char* kStatePrelude = R"(
bool resume=false,paused=false;uint samplesLeft,stateAt;
#define STATE(w) M32(pc.state+16ul+uint64_t(stateAt+(w)*pc.stride*pc.rows)*4ul).v
)";

static const char* kIdPrelude = R"(
uint idw(uint id,uint k){return id>=V.v[6]?0u:M32(at(2u)+uint64_t(id)*32ul+uint64_t(k*4u)).v;}
uvec3 bufSizeId(uint id){return uvec3(idw(id,2u),idw(id,3u),idw(id,4u));}
uint64_t bufGetId(uint id,uint es,uint64_t x,uint64_t y,uint64_t z){
uvec3 s=bufSizeId(id);
if(x>=uint64_t(s.x)||y>=uint64_t(s.y)||z>=uint64_t(s.z)){return at(0u);}
return packUint2x32(uvec2(idw(id,0u),idw(id,1u)))+uint64_t(es)*(x+uint64_t(s.x)*(y+uint64_t(s.y)*z));}
)";

static const char* kTexPrelude = R"(
layout(set=0,binding=2) uniform sampler2D T2[];
layout(set=0,binding=3) uniform usampler2D TU[];
layout(set=0,binding=4) uniform samplerCube TC[];
uint texFlags(uint id){return id>=V.v[7]?0u:M32(at(4u)+uint64_t(id)*4ul).v;}
vec4 tex2(uint id,vec2 p,float lod){
uint f=texFlags(id);
if((f&2u)==0u){return vec4(0);}
if((f&1u)!=0u){p/=vec2(textureSize(T2[nonuniformEXT(id)],0));}
return textureLod(T2[nonuniformEXT(id)],p,lod);}
uvec4 texU(uint id,vec2 p){
uint f=texFlags(id);
if((f&4u)==0u){return uvec4(0);}
if((f&1u)!=0u){p/=vec2(textureSize(TU[nonuniformEXT(id)],0));}
return textureLod(TU[nonuniformEXT(id)],p,0.0);}
vec4 texC(uint id,vec3 p,float lod){return (texFlags(id)&8u)==0u?vec4(0): textureLod(TC[nonuniformEXT(id)],p,lod);}
)";

struct Linker {
    const LinkInput& in;
    LinkOutput out;
    string fns, protos;
    std::set<string> done;
    Vec<std::pair<int, int>> traceQueue;         // depth, ray type
    std::set<std::pair<int, int>> traceSeen;
    std::set<ProgramInfo*> all;
    int rayTypes = 1;
    static const int kMaxDepth = 4;

    explicit Linker(const LinkInput& i) : in(i) {
        rayTypes = std::max<int>(1, (int)in.miss.size());
        for (auto& k : in.kinds) {
            rayTypes = std::max<int>(rayTypes, (int)std::max(k.anyHit.size(), k.closestHit.size()));
        }
    }

    static ProgramRef at(const Vec<ProgramRef>& v, int i) {
        return i < (int)v.size() ? v[i] : nullptr;
    }

    string traceName(int depth, int rt) {
        if (depth >= kMaxDepth) {
            return "traceNone";
        }
        if (traceSeen.insert({depth, rt}).second) {
            traceQueue.push_back({depth, rt});
        }
        return "trace_d" + itos(depth) + "_r" + itos(rt);
    }

    std::map<ProgramInfo*, int> ids;
    bool writesMemory = false;                  // programs other than ray generation
    uint32_t stateWords = 0;

    string program(const ProgramRef& p, int depth, bool instance, const string& suffix, const string& reportFn = "", const string& rq = "") {
        if (!ids.count(p.get())) {
            int n = (int)ids.size();
            ids[p.get()] = n;
        }
        string fn = "p" + itos(ids[p.get()]) + "_d" + itos(depth) + suffix;
        if (!done.insert(fn).second) {
            return fn;
        }
        all.insert(p.get());
        FnContext cx;
        cx.fn = fn;
        cx.depth = depth;
        cx.reportFn = reportFn;
        cx.rq = rq;
        cx.rayTypes = rayTypes;
        cx.pausable = suffix == "g";
        cx.traceFn = [this, depth](int rt) { return traceName(depth, rt); };
        uint32_t off = instance ? out.instanceRecords.at(p.get()) : out.globalRecords.at(p.get());
        cx.varBase = instance ? "giRec+" + itos(off) + "u" : itos(off) + "u";
        try {
            Translator t(*p, cx);
            fns += t.translate();
            stateWords = std::max(stateWords, t.stateWords);
            writesMemory |= !cx.pausable && t.writesMemory;
        } catch (std::exception& e) {
            fail(p->mod->file + ":" + p->entry->name + ": " + e.what());
        }
        return fn;
    }

    // switch over the hit kinds; body(k) returns code, empty if nothing to do
    string perKind(bool triangles, std::function<string(int)> body) {
        Vec<string> parts(in.kinds.size());
        std::map<string, Vec<int>> groups;
        for (size_t k = 0; k < in.kinds.size(); k++) {
            if (in.kinds[k].triangles == triangles) {
                groups[body((int)k)].push_back((int)k);
            }
        }
        if (groups.empty()) {
            return "";
        }
        if (groups.size() == 1) {
            return groups.begin()->first;
        }
        string o;
        bool first = true;
        for (auto& g : groups) {
            string c;
            for (int k : g.second) {
                c += (c.empty() ? "" : "||") + ("kind==" + itos(k) + "u");
            }
            o += (first ? "if(" : "else if(") + c + "){" + g.first + "}\n";
            first = false;
        }
        return o;
    }

    void genTrace(int depth, int rt) {
        string id = "_d" + itos(depth) + "_r" + itos(rt);
        string rq = "rq" + id;
        protos += "void trace" + id + "(vec3 o,vec3 d,float tmin,float tmax);\n";
        bool anyTri = false, anyBox = false, anyAh = false, anyCh = false, anyIsect = false;
        for (auto& k : in.kinds) {
            (k.triangles ? anyTri : anyBox) = true;
            anyAh |= k.triangles && (k.isect || at(k.anyHit, rt));
            anyIsect |= !k.triangles || k.isect;
            anyCh |= !!at(k.closestHit, rt);
        }
        if (anyIsect) {
            fns += "uint potential_" + rq + "(float t){float lim=rayQueryGetIntersectionTypeEXT(" + rq + ",true)==gl_RayQueryCommittedIntersectionNoneEXT?uintBitsToFloat(curRay[8]):rayQueryGetIntersectionTEXT(" + rq + ",true);\n";
            fns += "candT=t;return t>uintBitsToFloat(curRay[7])&&t<lim?1u:0u;}\n";
        }
        // programs are generated first so that they precede their callers
        auto intersect = [&](int k, const string& accept) {
            auto& h = in.kinds[k];
            ProgramRef ah = at(h.anyHit, rt);
            string rep = "report" + id + "_k" + itos(k);
            string f = "uint " + rep + "(uint mat){\ncurT=candT;ahr=0u;\n";
            if (ah) {
                f += program(ah, 0, true, "h") + "();\n";
            }
            f += "if(ahr==1u){return 0u;}\nsaveAttrs();" + accept + "if(ahr==2u){stopRay=true;}\nreturn 1u;}\n";
            fns += f;
            if (!h.isect) {
                return string();
            }
            string s = "stopRay=false;" + program(h.isect, 0, true, "i" + id + "_k" + itos(k), rep, rq) + "(prim);";
            return s + "if(stopRay){rayQueryTerminateEXT(" + rq + ");break;}";
        };
        string tri = perKind(true, [&](int k) {
            auto& h = in.kinds[k];
            ProgramRef ah = at(h.anyHit, rt);
            string s;
            if (h.isect) {
                return intersect(k, "rayQueryConfirmIntersectionEXT(" + rq + ");");
            }
            if (!ah) {
                return string("rayQueryConfirmIntersectionEXT(" + rq + ");");
            }
            if (h.attrib) {
                s += program(h.attrib, 0, true, "a") + "(prim);";
            }
            s += "ahr=0u;" + program(ah, 0, true, "h") + "();";
            s += "if(ahr!=1u){rayQueryConfirmIntersectionEXT(" + rq + ");if(ahr==2u){rayQueryTerminateEXT(" + rq + ");break;}}";
            return s;
        });
        string box = perKind(false, [&](int k) {
            return intersect(k, "rayQueryGenerateIntersectionEXT(" + rq + ",candT);");
        });
        string chTri = perKind(true, [&](int k) {
            auto& h = in.kinds[k];
            ProgramRef ch = at(h.closestHit, rt);
            string s;
            if (ch) {
                if (h.isect) {
                    s += "loadAttrs();";
                } else if (h.attrib) {
                    s += program(h.attrib, 0, true, "a") + "(prim);";
                }
                s += program(ch, depth + 1, true, "c") + "();";
            }
            return s;
        });
        string chBox = perKind(false, [&](int k) {
            ProgramRef ch = at(in.kinds[k].closestHit, rt);
            return ch ? "loadAttrs();" + program(ch, depth + 1, true, "c") + "();" : string();
        });
        string miss;
        if (at(in.miss, rt)) {
            miss = program(at(in.miss, rt), depth + 1, false, "m") + "();";
        }
        string f = "void trace" + id + "(vec3 o,vec3 d,float tmin,float tmax){\n";
        if (depth > 0) {
            f += "uint sRay[9]=curRay;float sT=curT;uint sGi=giRec;vec2 sB=bary;\n";
        }
        f += "curRay[0]=floatBitsToUint(o.x);curRay[1]=floatBitsToUint(o.y);curRay[2]=floatBitsToUint(o.z);\n";
        f += "curRay[3]=floatBitsToUint(d.x);curRay[4]=floatBitsToUint(d.y);curRay[5]=floatBitsToUint(d.z);\n";
        f += "curRay[6]=" + itos(rt) + "u;curRay[7]=floatBitsToUint(tmin);curRay[8]=floatBitsToUint(tmax);\n";
        // OptiX reports a ray with a non-finite origin or direction as an exception; Vulkan leaves it undefined.
        f += "bool ok=!(any(isnan(o))||any(isnan(d))||any(isinf(o))||any(isinf(d))||isnan(tmin)||isnan(tmax)||(d.x==0.0&&d.y==0.0&&d.z==0.0));\n";
        f += "if(ok){\n";
        string flags = anyAh ? "gl_RayFlagsNoneEXT" : "gl_RayFlagsOpaqueEXT";
        f += "rayQueryInitializeEXT(" + rq + ",TL," + flags + ",0xff,o,max(tmin,0.0),d,max(tmax,max(tmin,0.0)));\n";
        f += "while(rayQueryProceedEXT(" + rq + ")){\n";
        if ((anyTri && anyAh) || anyBox) {
            f += "giRec=V.v[8]+uint(rayQueryGetIntersectionInstanceCustomIndexEXT(" + rq + ",false))*V.v[9];uint kind=V.v[giRec];\n";
            f += "uint prim=V.v[giRec+1u]+uint(rayQueryGetIntersectionPrimitiveIndexEXT(" + rq + ",false));\n";
            if (anyTri && anyAh) {
                f += "if(rayQueryGetIntersectionTypeEXT(" + rq + ",false)==gl_RayQueryCandidateIntersectionTriangleEXT){\n";
                f += "curT=rayQueryGetIntersectionTEXT(" + rq + ",false);bary=rayQueryGetIntersectionBarycentricsEXT(" + rq + ",false);\n" + tri + "}\n";
            }
            if (anyBox) {
                f += "if(rayQueryGetIntersectionTypeEXT(" + rq + ",false)==gl_RayQueryCandidateIntersectionAABBEXT){\n" + box + "}\n";
            }
        }
        f += "}\nuint ct=rayQueryGetIntersectionTypeEXT(" + rq + ",true);\n";
        f += "if(ct==gl_RayQueryCommittedIntersectionNoneEXT){\ncurT=tmax;" + miss + "}else{\n";
        if (anyCh) {
            f += "curT=rayQueryGetIntersectionTEXT(" + rq + ",true);\n";
            f += "giRec=V.v[8]+uint(rayQueryGetIntersectionInstanceCustomIndexEXT(" + rq + ",true))*V.v[9];uint kind=V.v[giRec];\n";
            f += "uint prim=V.v[giRec+1u]+uint(rayQueryGetIntersectionPrimitiveIndexEXT(" + rq + ",true));\n";
            f += "if(ct==gl_RayQueryCommittedIntersectionTriangleEXT){bary=rayQueryGetIntersectionBarycentricsEXT(" + rq + ",true);\n" + chTri + "}\n";
            if (anyBox) {
                f += "else{" + chBox + "}\n";
            }
        }
        f += "}\n}\n";
        if (depth > 0) {
            f += "curRay=sRay;curT=sT;giRec=sGi;bary=sB;\n";
        }
        fns += f + "}\n";
        protos += "rayQueryEXT " + rq + ";\n";
    }

    void layout() {
        uint32_t w = kHeaderWords;
        auto global = [&](const ProgramRef& p) {
            if (p && !out.globalRecords.count(p.get())) {
                out.globalRecords[p.get()] = w;
                w += p->recordWords;
            }
        };
        global(in.raygen);
        for (auto& m : in.miss) {
            global(m);
        }
        out.instanceBase = w;
        uint32_t g = 2;             // kind, index of the first primitive
        auto inst = [&](const ProgramRef& p) {
            if (p && !out.instanceRecords.count(p.get())) {
                out.instanceRecords[p.get()] = g;
                g += p->recordWords;
            }
        };
        for (auto& k : in.kinds) {
            inst(k.attrib);
            inst(k.isect);
            for (auto& p : k.anyHit) {
                inst(p);
            }
            for (auto& p : k.closestHit) {
                inst(p);
            }
        }
        inst(in.bbox);
        out.instanceStride = g;
    }

    LinkOutput run() {
        layout();
        string mainFn;
        if (in.bbox) {
            string p = program(in.bbox, 0, true, "b");
            mainFn = "void main(){uint i=pc.origin.x+gl_GlobalInvocationID.x+gl_GlobalInvocationID.y*pc.dim.x;if(gl_GlobalInvocationID.x>=pc.dim.x||i>=pc.extra){return;}\ngiRec=V.v[8];" + p + "(i,at(10u)+uint64_t(i)*24ul);}\n";
        } else {
            string p = program(in.raygen, 0, false, "g");
            // trace functions may queue further traces from hit programs
            for (size_t i = 0; i < traceQueue.size(); i++) {
                auto t = traceQueue[i];
                genTrace(t.first, t.second);
            }
            string setup = "launchIdx[0]=i.x;launchIdx[1]=i.y;launchDim[0]=pc.dim.x;launchDim[1]=pc.dim.y;\n" + p + "();";
            mainFn = "void main(){uvec2 i=pc.origin+gl_GlobalInvocationID.xy;if(i.x>=pc.dim.x||i.y>=pc.dim.y){return;}\n";
            if (stateWords && writesMemory) {
                mainFn += "samplesLeft=0xffffffffu;" + setup + "}\n";
            } else if (stateWords) {
                out.stateWords = stateWords;
                mainFn += "stateAt=gl_GlobalInvocationID.x+gl_GlobalInvocationID.y*pc.stride;\nif(pc.more!=0u){if(STATE(0u)!=0u){return;}resume=true;}\nsamplesLeft=pc.samples;\n" + setup +
                          "\nSTATE(0u)=paused?0u:1u;if(paused){atomicAdd(M32(pc.state).v,1u);}}\n";
            } else {
                mainFn += setup + "}\n";
            }
        }
        std::map<string, uint32_t> attrs;
        std::map<string, const Symbol*> consts;
        int payload = 4;
        for (ProgramInfo* p : all) {
            payload = std::max(payload, p->payloadWords);
            for (auto& kv : p->mod->syms) {
                const Symbol& s = kv.second;
                if (s.kind == SymKind::Attribute) {
                    attrs[s.attr] = std::max(attrs[s.attr], (s.size + 3) / 4);
                } else if (s.kind == SymKind::Const) {
                    consts[s.name] = &s;
                }
            }
        }
        string h = "#version 460\n#extension GL_EXT_buffer_reference:require\n#extension GL_EXT_buffer_reference2:require\n#extension GL_EXT_scalar_block_layout:require\n"
                   "#extension GL_EXT_shader_explicit_arithmetic_types_int64:require\n#extension GL_EXT_shader_8bit_storage:require\n#extension GL_EXT_shader_16bit_storage:require\n"
                   "#extension GL_EXT_nonuniform_qualifier:require\n#extension GL_EXT_spirv_intrinsics:require\n";
        out.usesTrace = !traceQueue.empty();
        if (out.usesTrace) {
            h += "#extension GL_EXT_ray_query:require\n";
        }
        if (in.floatControls) {
            h += "spirv_execution_mode(extensions=[\"SPV_KHR_float_controls\"],capabilities=[4466],4461,32);\n";
        }
        h += kPrelude;
        if (fns.find("bufGetId(") != string::npos || fns.find("bufSizeId(") != string::npos) {
            h += kIdPrelude;
        }
        if (fns.find("tex2(") != string::npos || fns.find("texC(") != string::npos || fns.find("texU(") != string::npos) {
            h += kTexPrelude;
        }
        if (out.usesTrace) {
            h += "layout(set=0,binding=1) uniform accelerationStructureEXT TL;\n";
        }
        h += "uint launchIdx[2];uint launchDim[2];uint curRay[9];uint prd[" + itos(payload) + "];\nfloat curT;float candT;vec2 bary;uint giRec;uint ahr;bool stopRay;\n";
        string sv, ld;
        for (auto& a : attrs) {
            string n = "A_" + a.first;
            h += "uint " + n + "[" + itos(a.second) + "];uint S" + n + "[" + itos(a.second) + "];\n";
            sv += "S" + n + "=" + n + ";";
            ld += n + "=S" + n + ";";
        }
        if (stateWords) {
            h += kStatePrelude;
        }
        h += "void saveAttrs(){" + sv + "}\nvoid loadAttrs(){" + ld + "}\nvoid traceNone(vec3 o,vec3 d,float a,float b){}\n";
        for (auto& c : consts) {
            const Symbol& s = *c.second;
            if (s.name[0] == '$' || s.name == "cs") {
                continue;
            }
            string n = "C_" + s.name.substr(s.name.find_first_not_of("_$"));
            if (fns.find(n) == string::npos) {
                continue;
            }
            string v;
            for (size_t i = 0; i + 3 < s.init.size(); i += 4) {
                uint32_t x;
                memcpy(&x, &s.init[i], 4);
                v += (i ? "," : "") + itos(x) + "u";
            }
            h += "const uint " + n + "[" + itos((long long)s.init.size() / 4) + "]=uint[](" + v + ");\n";
        }
        out.glsl = h + protos + fns + mainFn;
        return out;
    }
};

LinkOutput linkPrograms(const LinkInput& in) {
    return Linker(in).run();
}

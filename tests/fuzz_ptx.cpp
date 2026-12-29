// Feeds randomly damaged copies of Bakery's .ptx files to the translator. Every case runs in its own process:
// it must finish or fail with an exception. Usage: fuzz_ptx <folder with .ptx> <seed> <cases> <file>...
#include "ptx.hpp"
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <random>
#include <sstream>
#include <sys/wait.h>
#include <unistd.h>

static std::string slurp(const std::string& f) {
    std::ifstream i(f, std::ios::binary);
    std::stringstream s;
    s << i.rdbuf();
    return s.str();
}

static void damage(std::string& t, std::mt19937& r) {
    int edits = 1 + r() % 4;
    for (int e = 0; e < edits && !t.empty(); e++) {
        size_t p = r() % t.size();
        size_t eol = t.find('\n', p);
        size_t bol = t.rfind('\n', p);
        bol = bol == std::string::npos ? 0 : bol + 1;
        eol = eol == std::string::npos ? t.size() : eol + 1;
        switch (r() % 9) {
        case 0: t[p] = (char)r(); break;
        case 1: t.resize(p); break;
        case 2: t.erase(p, r() % 40); break;
        case 3: t.erase(bol, eol - bol); break;
        case 4: t.insert(bol, t.substr(bol, eol - bol)); break;
        case 5: t.insert(p, "4294967295"); break;
        case 6: t[p] = "[](){},;:.%@!-0\0"[r() % 16]; break;
        case 7: {
            std::string line = t.substr(bol, eol - bol);
            size_t q = r() % t.size();
            size_t b2 = t.rfind('\n', q);
            t.insert(b2 == std::string::npos ? 0 : b2 + 1, line);
            break;
        }
        default: {
            size_t c = t.find(',', p);
            if (c != std::string::npos) {
                t.erase(c, 1);
            }
        }
        }
    }
}

int main(int argc, char** argv) {
    std::string dir = argv[1];
    int seed = atoi(argv[2]), cases = atoi(argv[3]), crashed = 0, rejected = 0, accepted = 0;
    for (int i = 0; i < cases; i++) {
        std::string f = argv[4 + (seed + i) % (argc - 4)];
        fflush(stdout);
        pid_t pid = fork();
        if (!pid) {
            alarm(20);
            std::mt19937 r(seed + i);
            std::string t = slurp(dir + "/" + f);
            damage(t, r);
            try {
                auto m = PtxModule::parse(f, t);
                for (auto& e : m->entries) {
                    LinkInput in;
                    auto p = ProgramInfo::create(m, e.first);
                    if (e.first.find("oxMain") != std::string::npos) {
                        in.raygen = p;
                        HitKind k;
                        k.anyHit = {p, p};
                        k.closestHit = {p, p};
                        in.miss = {p, p};
                        in.kinds = {k};
                    } else if (e.first.find("bbox") != std::string::npos) {
                        in.bbox = p;
                    } else {
                        continue;
                    }
                    linkPrograms(in);
                }
            } catch (std::exception& e) {
                _exit(1);
            }
            _exit(0);
        }
        int st;
        waitpid(pid, &st, 0);
        if (WIFEXITED(st) && WEXITSTATUS(st) <= 1) {
            (WEXITSTATUS(st) ? rejected : accepted)++;
        } else {
            crashed++;
            printf("CRASH seed %d file %s status %x\n", seed + i, f.c_str(), st);
        }
    }
    printf("%d accepted, %d rejected, %d crashed\n", accepted, rejected, crashed);
    return crashed != 0;
}

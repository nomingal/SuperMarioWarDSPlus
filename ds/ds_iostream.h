// Lightweight replacement for <iostream>/<sstream> on the DS.
// The game only uses std::cout/std::endl for logging and std::ostringstream
// to build a couple of paths; the real iostreams pull ~200 KB of locale code
// into the 4 MB of RAM, so these small printf based versions are used instead.
#ifndef DS_IOSTREAM_H
#define DS_IOSTREAM_H

#include <cstdio>
#include <string>

namespace dsio {

struct Out {
    FILE *f;
    explicit Out(FILE *file) : f(file) {}
    Out &operator<<(const char *s) { if (s) fputs(s, f); return *this; }
    Out &operator<<(const std::string &s) { fputs(s.c_str(), f); return *this; }
    Out &operator<<(char c) { fputc(c, f); return *this; }
    Out &operator<<(unsigned char c) { fprintf(f, "%u", (unsigned)c); return *this; }
    Out &operator<<(bool v) { fputs(v ? "1" : "0", f); return *this; }
    Out &operator<<(short v) { fprintf(f, "%d", (int)v); return *this; }
    Out &operator<<(unsigned short v) { fprintf(f, "%u", (unsigned)v); return *this; }
    Out &operator<<(int v) { fprintf(f, "%d", v); return *this; }
    Out &operator<<(unsigned int v) { fprintf(f, "%u", v); return *this; }
    Out &operator<<(long v) { fprintf(f, "%ld", v); return *this; }
    Out &operator<<(unsigned long v) { fprintf(f, "%lu", v); return *this; }
    Out &operator<<(long long v) { fprintf(f, "%lld", v); return *this; }
    Out &operator<<(unsigned long long v) { fprintf(f, "%llu", v); return *this; }
    Out &operator<<(double v) { fprintf(f, "%g", v); return *this; }
    Out &operator<<(const void *p) { fprintf(f, "%p", p); return *this; }
    Out &operator<<(Out &(*fn)(Out &)) { return fn(*this); }
};

inline Out &endl(Out &o) { fputc('\n', o.f); fflush(o.f); return o; }
inline Out &flush(Out &o) { fflush(o.f); return o; }

extern Out cout;
extern Out cerr;

// minimal string builder used where the game had std::ostringstream
struct ostringstream {
    std::string s;
    ostringstream &operator<<(const char *v) { if (v) s += v; return *this; }
    ostringstream &operator<<(const std::string &v) { s += v; return *this; }
    ostringstream &operator<<(char v) { s += v; return *this; }
    ostringstream &operator<<(int v) { s += std::to_string(v); return *this; }
    ostringstream &operator<<(unsigned v) { s += std::to_string(v); return *this; }
    ostringstream &operator<<(short v) { s += std::to_string(v); return *this; }
    ostringstream &operator<<(unsigned short v) { s += std::to_string(v); return *this; }
    ostringstream &operator<<(long v) { s += std::to_string(v); return *this; }
    ostringstream &operator<<(unsigned long v) { s += std::to_string(v); return *this; }
    ostringstream &operator<<(unsigned char v) { s += std::to_string((unsigned)v); return *this; }
    std::string str() const { return s; }
};

} // namespace dsio

namespace std {
using dsio::cout;
using dsio::cerr;
using dsio::endl;
using dsio::flush;
}

#endif

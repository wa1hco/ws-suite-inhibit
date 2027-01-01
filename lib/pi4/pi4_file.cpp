// pi4_file: dekodiert PI4-Baken-Aufnahmen (6k- oder 12k-WAV) zeitrichtig.
// Nutzung:
//   pi4.exe datei1.wav [datei2.wav ...]        - dekodieren, Ergebnisse ausgeben
//   pi4.exe -w datum ordner datei1.wav ...     - zusaessig 32-s-Slices je Slot
//                                                nach <ordner> schreiben (WS-importtauglich)
// Die Slot-Ausrichtung kommt aus dem Dateinamen (_HHMMSS_); ohne diesen wird
// gleitend ueber alle 5-s-Offsetscans probiert.
// (c) 2026, portiert von Hermes fuer DG2YCB - GPL wie lib/pi4.
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <cerrno>
#include <cmath>
#include <string>
#include <vector>
#include <algorithm>
#include "pi4_decoder.hpp"

struct Wav { int fs=0, nch=1; std::vector<int16_t> s; };

static bool readWav(const char* path, Wav& w) {
    FILE* f = fopen(path, "rb"); if (!f) { printf("  (kann nicht oeffnen: %s)\n", path); return false; }
    char id[4]; if (fread(id,1,4,f)!=4 || memcmp(id,"RIFF",4)) { fclose(f); return false; }
    fseek(f,4,SEEK_CUR);
    if (fread(id,1,4,f)!=4 || memcmp(id,"WAVE",4)) { fclose(f); return false; }
    while (true) {
        char ck[4]; uint32_t cs;
        if (fread(ck,1,4,f)!=4) break;
        if (fread(&cs,4,1,f)!=1) break;
        if (!memcmp(ck,"fmt ",4)) {
            uint16_t fmt,ch,bw; uint32_t sr,br;
            if (fread(&fmt,2,1,f)!=1 || fread(&ch,2,1,f)!=1 || fread(&sr,4,1,f)!=1 ||
                fread(&br,4,1,f)!=1 || fread(&bw,2,1,f)!=1) break;
            fseek(f,(long)(cs-14),SEEK_CUR);
            w.fs=(int)sr; w.nch=ch;
        } else if (!memcmp(ck,"data",4)) {
            size_t ns = cs/2; w.s.resize(ns);
            w.s.resize(fread(w.s.data(),2,ns,f));   // PI-RX files declare more than they hold
            if (cs&1) fseek(f,1,SEEK_CUR);
            break;
        } else fseek(f,(long)(cs+(cs&1)),SEEK_CUR);
    }
    fclose(f);
    return w.fs==6000 || w.fs==12000;
}

static bool writeWav12k(const std::string& path, const std::vector<double>& x, size_t a, size_t len) {
    FILE* f=fopen(path.c_str(),"wb"); if(!f) return false;
    uint32_t dlen=(uint32_t)(len*2), rlen=36+dlen-8;
    fwrite("RIFF",1,4,f); fwrite(&rlen,4,1,f); fwrite("WAVEfmt ",1,8,f);
    uint32_t cs=16; fwrite(&cs,4,1,f);
    uint16_t fmt=1,ch=1,ba=2,bits=16; uint32_t sr=12000,br=24000;
    fwrite(&fmt,2,1,f);fwrite(&ch,2,1,f);fwrite(&sr,4,1,f);fwrite(&br,4,1,f);fwrite(&ba,2,1,f);fwrite(&bits,2,1,f);
    fwrite("data",1,4,f); fwrite(&dlen,4,1,f);
    for(size_t i=0;i<len;i++){ double v=std::max(-1.0,std::min(0.9999,x[a+i])); int16_t v16=(int16_t)(v*32767.0); fwrite(&v16,2,1,f);}
    fclose(f); return true;
}

static int slotSecFromName(const char* path) {
    std::string fn(path);
    size_t u2 = fn.find('_'); if (u2==std::string::npos) return -1;
    size_t u3 = fn.find('_',u2+1); if (u3==std::string::npos) return -1;
    std::string ts = fn.substr(u3+1, 6);
    if (ts.size()!=6) return -1;
    int h=atoi(ts.substr(0,2).c_str()), m=atoi(ts.substr(2,2).c_str()), sec=atoi(ts.substr(4,2).c_str());
    if (h>23||m>59||sec>59) return -1;
    return sec;
}

int main(int argc,char**argv) {
    bool writeSlices=false; std::string outdir; int i0=1; bool aligned=false;
    if (argc>1 && !strcmp(argv[1],"-s")) { aligned=true; i0=2; }
    if (argc>2 && !strcmp(argv[1],"-w")) { writeSlices=true; outdir=argv[2]; i0=3; }
    if (argc<=i0) { printf("nutze: pi4_file.exe [-w outdir] datei.wav [..]\n"); return 2; }
    int ok=0;
    for (int fa=i0; fa<argc; fa++) {
        const char* path=argv[fa];
        Wav w; if (!readWav(path,w)) continue;
        std::vector<double> x;
        if (w.fs==6000) {
            x.resize(w.s.size()*2-1);
            for (size_t i=0;i<w.s.size();i++){ x[2*i]=w.s[i]/32768.0;
                if (2*i+1<x.size()) x[2*i+1]=(w.s[i]+(i+1<w.s.size()?w.s[i+1]:w.s[i]))/2.0/32768.0; }
        } else {
            x.resize(w.s.size());
            for (size_t i=0;i<x.size();i++) x[i]=w.s[i]/32768.0;
        }
        double sek = x.size()/12000.0;
        printf("\n== %s  (%.0f s @12k %s)\n", path, sek, w.fs==6000?"aus 6k hochgetaktet":"" );
        int ss = slotSecFromName(path);
        std::vector<int> slots;
        if (ss>=0) { int f0=(60-ss)%60; for (int s=f0; s+28.5<sek; s+=60) slots.push_back(s); }
        else { for (int s=0; s+27.5<sek; s+=5) slots.push_back(s); }
        if (aligned) { slots.clear(); slots.push_back(3); }
        int nutc = 120000;
        if (ss>=0) { std::string fn(path); size_t u2=fn.find('_'), u3=fn.find('_',u2+1);
            nutc = atoi(fn.substr(u3+1,6).c_str()); }
        int found=0;
        for (int s : slots) {
            int a = std::max(0, s-3)*12000;
            int len = std::min<int>(32*12000, (int)x.size()-a);
            if (len < 27*12000) continue;
            bool got=false;
            for (int C=100; C<=1400 && !got; C+=50) {
                pi4::Pi4Decoder d;
                auto res = d.decodePi4(x.data()+a, len, nutc, 1, 400, 40, C+357.098, 16);
                for (auto&r : res) {
                    if (r.message.empty() || r.message=="?") continue;
                    found++; ok++; got=true;
                    printf("   slot %4.0fs  '%-8s'  snr=%3d  dt=%5.2f  %s  (Suchmitte %d)\n",
                           (double)s, r.message.c_str(), r.snr, r.dt, r.flag.c_str(), C);
                    if (writeSlices) {
                        size_t len2 = std::min<size_t>(32*12000, x.size()-(size_t)a);
                        std::string base(path); size_t slash=base.find_last_of("\\/");
                        base = (slash==std::string::npos)?base:base.substr(slash+1);
                        char nm[300]; snprintf(nm,sizeof nm,"%s\\%s_slice%03ds.wav", outdir.c_str(), base.c_str(), a/12000);
                        if (writeWav12k(nm,x,a,len2)) printf("        Slice: %s\n", nm);
                    }
                    break;
                }
            }
        }
        if (!found) printf("   (kein Decode in %d Slots/Fenstern)\n",(int)slots.size());
    }
    printf("\ninsgesamt %d Decode(s)\n", ok);
    return ok?0:1;
}

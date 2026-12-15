#include "metadata.h"
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

namespace song {
namespace {
using Byte = unsigned char;
constexpr unsigned max_tag = 6u << 20, max_picture = 4u << 20;
struct Name { const char *id, *old; Field field; };
constexpr Name names[] = {
    {"TIT2","TT2",Title},{"TPE1","TP1",Artist},{"TALB","TAL",Album},{"TPE2","TP2",AlbumArtist},
    {"TCOM","TCM",Composer},{"TEXT","TXT",Lyricist},{"TPE3","TP3",Conductor},{"TPE4","TP4",Remixer},
    {"TDRC","",Date},{"TYER","TYE",Date},{"TRCK","TRK",TrackNo},{"TPOS","TPA",Disc},{"TCON","TCO",Genre},
    {"TBPM","TBP",Bpm},{"TPUB","TPB",Publisher},{"TCOP","TCR",Copyright},{"TSSE","TSS",Encoder},
    {"TENC","TEN",Encoder},{"TLAN","TLA",Language},{"TIT3","TT3",Subtitle},{"TIT1","TT1",Group},
    {"TSRC","TRC",Isrc},{"TOPE","TOA",OriginalArtist},{"TOAL","TOT",OriginalAlbum},{"TKEY","TKE",Key},{"TMOO","",Mood}
};
unsigned be(const Byte *p, unsigned bytes) {
    unsigned x=0; while(bytes--) x=(x<<8)|*p++; return x;
}
bool sync_size(const Byte *p, unsigned &n) {
    if ((p[0]|p[1]|p[2]|p[3])&128) return false;
    n=(unsigned(p[0])<<21)|(unsigned(p[1])<<14)|(unsigned(p[2])<<7)|p[3]; return true;
}
unsigned unescape(Byte *p, unsigned n) {
    unsigned used=0;
    for(unsigned i=0;i<n;++i) { Byte b=p[i]; p[used++]=b; if(b==255 && i+1<n && !p[i+1]) ++i; }
    return used;
}
unsigned terminator(const Byte *p,unsigned n,Byte enc) {
    unsigned step=(enc==1 || enc==2)?2:1;
    for(unsigned i=0;i+step<=n;i+=step) if(!p[i] && (step==1 || !p[i+1])) return i+step;
    return 0;
}
// Convert on scalar boundaries, never output a partial UTF-8 sequence. Strip
// display controls and bidi overrides. Embedded NULs separate multiple values.
void decode(char *out,unsigned cap,const Byte *p,unsigned n,Byte enc,bool le=true) {
    unsigned pos=0; bool separate=false; out[0]=0;
    if(enc>3) return;
    if(enc==2) le=false;
    for(unsigned i=0;i<n && pos+1<cap;) {
        unsigned c=p[i++];
        if(enc==1 || enc==2) {
            if(i>=n) break;
            unsigned b=p[i++];
            if(c==255 && b==254) { le=true; continue; }
            if(c==254 && b==255) { le=false; continue; }
            c=le?c|(b<<8):(c<<8)|b;
            if(c>=0xd800 && c<=0xdbff && i+2<=n) {
                unsigned d=le?p[i]|(p[i+1]<<8):be(p+i,2);
                if(d>=0xdc00 && d<=0xdfff) { c=0x10000+((c-0xd800)<<10)+(d-0xdc00);i+=2; }
            }
            if(c>=0xd800 && c<=0xdfff) c=0xfffd;
        } else if(enc==3 && c>=128) {
            unsigned k=c>=194 && c<=223?1:c>=224 && c<=239?2:c>=240 && c<=244?3:0;
            unsigned v=k?c&((1u<<(6-k))-1u):0; bool ok=k && k<=n-i;
            for(unsigned j=0;ok && j<k;++j) { ok=(p[i+j]&0xc0)==0x80;v=(v<<6)|(p[i+j]&63); }
            if(ok && v>=(k==1?128u:k==2?2048u:65536u) && v<=0x10ffff && !(v>=0xd800 && v<=0xdfff)) { c=v;i+=k; }
            else c=0xfffd;
        }
        if(!c){separate=pos!=0;continue;}
        if(c==0xfeff || (c>=0x202a && c<=0x202e) || (c>=0x2066 && c<=0x2069)) continue;
        if(c<32 || (c>=127 && c<=159)) c=' ';
        if(c==' ' && (!pos || out[pos-1]==' ' || separate)) continue;
        unsigned width=c<128?1:c<2048?2:c<65536?3:4;
        if(pos+(separate?3:0)+width>=cap) break;
        if(separate) { out[pos++]=' ';out[pos++]='/';out[pos++]=' ';separate=false; }
        if(width==1) out[pos++]=(char)c;
        else {
            out[pos++]=(char)((width==2?0xc0:width==3?0xe0:0xf0)|(c>>(6*(width-1))));
            for(unsigned j=width-1;j;--j) out[pos++]=(char)(0x80|((c>>(6*(j-1)))&63));
        }
    }
    while(pos && out[pos-1]==' ') --pos;
    out[pos]=0;
}
struct Picture { const Byte *data; unsigned size; };
struct Pictures { Picture front, other; };
void picture(Pictures &pics,const Byte *p,unsigned n,bool old) {
    if(n<6 || p[0]>3 || n>max_picture+1024) return;
    Byte enc=*p++; --n;
    if(old) { p+=3;n-=3; }
    else { unsigned m=0;while(m<n && p[m])++m; if(m+2>=n)return; p+=m+1;n-=m+1; }
    Byte type=*p++;--n; unsigned skip=terminator(p,n,enc); if(!skip)return; p+=skip;n-=skip;
    if(n<8 || n>max_picture || (memcmp(p,"\x89PNG\r\n\x1a\n",8) && !(p[0]==255&&p[1]==216&&p[2]==255))) return;
    Picture &slot=type==3?pics.front:pics.other;
    if(!slot.data) slot={p,n};
}
void extra(Tags &t,const char *label,const Byte *p,unsigned n,Byte enc,bool le) {
    if(!label[0] || t.extras>=sizeof(t.extra)/sizeof(*t.extra)) return;
    auto &e=t.extra[t.extras]; decode(e.text,sizeof(e.text),p,n,enc,le);
    if(e.text[0]) { snprintf(e.label,sizeof(e.label),"%s",label);++t.extras; }
}
void frame(Tags &t,Pictures &pics,const char *id,const Byte *p,unsigned n) {
    if(!n)return;
    if(!strcmp(id,"APIC")||!strcmp(id,"PIC")){ picture(pics,p,n,id[0]=='P');return; }
    if(id[0]=='W' && strcmp(id,"WXXX") && strcmp(id,"WXX")){ extra(t,id,p,n,0,true);return; }
    Byte enc=*p++;--n; if(enc>3)return;
    bool comment=!strcmp(id,"COMM")||!strcmp(id,"COM"), lyrics=!strcmp(id,"USLT")||!strcmp(id,"ULT");
    bool custom=!strcmp(id,"TXXX")||!strcmp(id,"TXX"), url=!strcmp(id,"WXXX")||!strcmp(id,"WXX");
    if(comment||lyrics||custom||url){
        if(comment||lyrics){ if(n<3)return;p+=3;n-=3; }
        bool le=!(enc==2 || (n>=2 && p[0]==254 && p[1]==255));
        unsigned end=terminator(p,n,enc);if(!end)return;
        if(custom||url){char label[64];decode(label,sizeof(label),p,end,enc,le);extra(t,label[0]?label:id,p+end,n-end,url?0:enc,le);}
        else {char *out=t.value[comment?Comment:Lyrics]; if(!*out)decode(out,sizeof(t.value[0]),p+end,n-end,enc,le);}
        return;
    }
    if(id[0]!='T')return;
    for(const Name &name:names) if(!strcmp(id,name.id)||!strcmp(id,name.old)) {
        char *out=t.value[name.field]; if(!*out || !strcmp(id,"TDRC")) decode(out,sizeof(t.value[0]),p,n,enc); return;
    }
    extra(t,id,p,n,enc,true);
}
void parse(Tags &t, Byte *data,unsigned n,unsigned version,Byte flags) {
    if(version==2 && (flags&0x40))return; // compressed whole tag
    if(version<4 && (flags&0x80)) n=unescape(data,n);
    unsigned pos=0;
    if(version>=3 && (flags&0x40)) {
        if(n<4)return;
        if(version==3){unsigned ext=be(data,4);if(ext<6||ext>n-4)return;pos=ext+4;}
        else if(!sync_size(data,pos)||pos<6||pos>n)return;
    }
    Pictures pics={};
    for(unsigned iter=0; iter<4096; ++iter) {
        unsigned head=version==2?6:10, idlen=version==2?3:4;
        if(n-pos<head || !data[pos])break;
        Byte *h=data+pos;char id[5]={};
        for(unsigned j=0;j<idlen;++j) {
            if(!((h[j]>='A'&&h[j]<='Z')||(h[j]>='0'&&h[j]<='9'))) goto done;
            id[j]=(char)h[j];
        }
        unsigned size=0;
        if(version==4){if(!sync_size(h+4,size))break;} else size=be(h+idlen,version==2?3:4);
        pos+=head; if(size>n-pos)break;
        Byte *p=data+pos; pos+=size; if(!size)continue;
        if(version==3){if(h[9]&0xc0)continue;if(h[9]&0x20){++p;--size;}}
        if(version==4){
            if(h[9]&0x0c)continue; // encryption/compression not interpreted
            if((flags&0x80)||(h[9]&2)) size=unescape(p,size);
            if(h[9]&0x40){if(!size)continue;++p;--size;}
            if(h[9]&1){unsigned indicated;if(size<4||!sync_size(p,indicated)||indicated!=size-4)continue;p+=4;size-=4;}
        }
        frame(t,pics,id,p,size);
    }
done:
    if(pics.front.data) t.has_cover=thumbnail(pics.front.data,pics.front.size,t.rgba);
    if(!t.has_cover && pics.other.data) t.has_cover=thumbnail(pics.other.data,pics.other.size,t.rgba);
}
const char *const genres[]={"Blues","Classic Rock","Country","Dance","Disco","Funk","Grunge","Hip-Hop","Jazz","Metal","New Age","Oldies","Other","Pop","R&B","Rap","Reggae","Rock","Techno","Industrial","Alternative","Ska","Death Metal","Pranks","Soundtrack","Euro-Techno","Ambient","Trip-Hop","Vocal","Jazz+Funk","Fusion","Trance","Classical","Instrumental","Acid","House","Game","Sound Clip","Gospel","Noise","Alternative Rock","Bass","Soul","Punk","Space","Meditative","Instrumental Pop","Instrumental Rock","Ethnic","Gothic","Darkwave","Techno-Industrial","Electronic","Pop-Folk","Eurodance","Dream","Southern Rock","Comedy","Cult","Gangsta","Top 40","Christian Rap","Pop/Funk","Jungle","Native US","Cabaret","New Wave","Psychedelic","Rave","Showtunes","Trailer","Lo-Fi","Tribal","Acid Punk","Acid Jazz","Polka","Retro","Musical","Rock & Roll","Hard Rock"};
void v1(Tags &t,const Byte *p) {
    if(memcmp(p,"TAG",3)) return;
    if(!t.version)t.version=1;
    bool track=!p[125] && p[126];
    struct Legacy { Field f; unsigned at,len; };
    const Legacy fields[]={{Title,3,30},{Artist,33,30},{Album,63,30},{Date,93,4},{Comment,97,track?28u:30u}};
    for(const Legacy &f:fields) if(!t.value[f.f][0]) decode(t.value[f.f],sizeof(t.value[0]),p+f.at,f.len,0);
    if(track && !t.value[TrackNo][0])snprintf(t.value[TrackNo],sizeof(t.value[0]),"%u",(unsigned)p[126]);
    if(p[127]!=255 && !t.value[Genre][0]) {
        if(p[127]<sizeof(genres)/sizeof(*genres)) strcpy(t.value[Genre],genres[p[127]]);
        else snprintf(t.value[Genre],sizeof(t.value[0]),"#%u",(unsigned)p[127]);
    }
}
bool exact(int fd,Byte *p,unsigned n) {
    while(n){ssize_t got=read(fd,p,n); if(got<0 && errno==EINTR)continue;if(got<=0)return false;p+=got;n-=(unsigned)got;}
    return true;
}
} // namespace
void load(const char *path, Tags &out) {
    memset(&out,0,sizeof(out));
    int fd=open(path,O_RDONLY|O_CLOEXEC);if(fd<0)return;
    Byte h[10]; off_t length=lseek(fd,0,SEEK_END);
    if(length>=10 && lseek(fd,0,SEEK_SET)==0 && exact(fd,h,10) && memcmp(h,"RIFF",4)) {
        unsigned n=0;
        if(!memcmp(h,"ID3",3) && h[3]>=2 && h[3]<=4 && sync_size(h+6,n) && n && n<=max_tag && n<=(uint64_t)length-10){
            Byte *buf=(Byte *)malloc(n);
            if(buf){if(exact(fd,buf,n)){out.version=h[3];parse(out,buf,n,h[3],h[5]);}free(buf);}
        }
        Byte tail[128];
        if(length>=128 && lseek(fd,length-128,SEEK_SET)==length-128 && exact(fd,tail,128))v1(out,tail);
    }
    close(fd);
}
} // namespace song

#pragma once
#include <cstdint>
#include <cstring>
#include <limits>

// Strict, bounded parser for the private observer pipe. Malformed/unknown data
// is a coverage failure, never a zero counter or a fabricated display event.
namespace PassiveDisplayProtocol {
enum class Kind { Hello, Status, Event, Error };
// Session-local stream IDs only. No adapter or scan address crosses the pipe.
// priorScan compares the immediately preceding DPC's surface with its own
// predecessor (0 unknown, 1 same, 2 different).
struct VSyncDpc {
    uint32_t stream=0, ordinal=0, frame=0, priorScan=0;
    uint64_t prior=0;
};

// One ProcessTrace thread. Keep single-plane and MPO observations separate:
// the same physical refresh can generate both. Never count an HSync.
class VSyncHistory {
    struct Channel {
        uint64_t adapter=0, at=0, scan=0;
        uint32_t source=0, target=0, stream=0, ordinal=0, comparison=0;
        bool multi=false;
    } channels[16]{};
    uint32_t next=0;
public:
    VSyncDpc Record(uint64_t at, uint64_t adapter, uint32_t source, uint32_t target,
                    uint32_t frame, uint64_t scan, bool multi) noexcept {
        if (!adapter || !at || source==UINT32_MAX || (!multi && target==UINT32_MAX)) return {};
        for (auto& c:channels) {
            if (c.adapter && (c.adapter!=adapter || c.source!=source ||
                c.target!=target || c.multi!=multi)) continue;
            if (!c.adapter || at<=c.at || c.ordinal==UINT32_MAX) {
                // A reordered event breaks continuity. Start a new stream.
                if (next==UINT32_MAX/2) return {};
                c={};
                c.adapter=adapter; c.source=source; c.target=target; c.multi=multi;
                c.stream=(++next<<1) | uint32_t(multi);
            }
            const VSyncDpc stamp{c.stream,++c.ordinal,frame,c.comparison,c.at};
            c.comparison=!scan || !c.scan ? 0u : scan==c.scan ? 1u : 2u;
            c.scan=scan;
            c.at=at;
            return stamp;
        }
        return {}; // excess outputs are unattributed, never aliased
    }
};
struct Message {
    Kind kind = Kind::Error;
    uint32_t version=0, status=0, processId=0, threadId=0, disposition=0, mode=0, flags=0;
    uint64_t frequency=0, eventsLost=0, buffersLost=0, overflows=0, address=0, start=0, screen=0;
    bool lossKnown=true;
    uint64_t packetEnd=0, waitBegin=0, waitEnd=0;
    uint32_t screenSourceId=UINT32_MAX; // zero is a real VidPN source
    VSyncDpc dpc{};
};
class Reader {
    const char* cursor;
public:
    explicit Reader(const char* value) : cursor(value) {}
    bool Word(const char* value) {
        const auto n=std::strlen(value);
        if(std::strncmp(cursor,value,n)!=0 || cursor[n]!=' ') return false;
        cursor+=n+1; return true;
    }
    bool Number(uint64_t& value, unsigned base=10) {
        while(*cursor==' ') ++cursor;
        if(base==16) {
            if(cursor[0]!='0' || (cursor[1]!='x' && cursor[1]!='X')) return false;
            cursor+=2;
        }
        value=0; bool any=false;
        for(;;) {
            const unsigned char c=static_cast<unsigned char>(*cursor);
            const unsigned digit=c>='0' && c<='9' ? c-'0' :
                base==16 && c>='a' && c<='f' ? c-'a'+10 :
                base==16 && c>='A' && c<='F' ? c-'A'+10 : 255;
            if(digit>=base) break;
            if(value>((std::numeric_limits<uint64_t>::max)()-digit)/base) return false;
            value=value*base+digit; ++cursor; any=true;
        }
        return any && (*cursor==' ' || !*cursor);
    }
    bool Number(uint32_t& value, unsigned base=10) {
        uint64_t wide=0;
        if(!Number(wide,base) || wide>UINT32_MAX) return false;
        value=static_cast<uint32_t>(wide); return true;
    }
    bool Loss(uint64_t& value, bool& known) {
        while(*cursor==' ') ++cursor;
        if(cursor[0]=='-' && cursor[1]=='1' && (cursor[2]==' ' || !cursor[2])) {
            cursor+=2; value=0; known=false; return true;
        }
        return Number(value);
    }
    bool End() { while(*cursor==' ') ++cursor; return !*cursor; }
};
inline bool Parse(const char* line, Message& out) {
    if(!line) return false;
    size_t size=0; while(size<256 && line[size]) ++size;
    if(!size || size==256) return false;
    Message next;
    Reader hello(line), status(line), event(line), error(line);
    const bool withDpc=event.Word("EVENT5");
    const bool withSource=withDpc || event.Word("EVENT4");
    const bool withWait=withSource || event.Word("EVENT3");
    const bool withPacket=withWait || event.Word("EVENT2");
    if(hello.Word("HELLO")) {
        next.kind=Kind::Hello;
        if(!hello.Number(next.version) || !hello.Number(next.frequency) || !hello.End() || !next.frequency || next.frequency>INT64_MAX) return false;
    } else if(status.Word("STATUS")) {
        next.kind=Kind::Status;
        if(!status.Number(next.status) || !status.Loss(next.eventsLost,next.lossKnown) ||
            !status.Loss(next.buffersLost,next.lossKnown) || !status.Loss(next.overflows,next.lossKnown) || !status.End()) return false;
    } else if(withPacket || event.Word("EVENT")) {
        next.kind=Kind::Event;
        if(!event.Number(next.processId) || !event.Number(next.threadId) || !event.Number(next.address,16) ||
            !event.Number(next.start) || !event.Number(next.screen) || !event.Number(next.disposition) ||
            !event.Number(next.mode) || !event.Number(next.flags,16) ||
            (withPacket && (!event.Number(next.packetEnd) || next.packetEnd>INT64_MAX)) ||
            (withWait && (!event.Number(next.waitBegin) || !event.Number(next.waitEnd) ||
                next.waitBegin>next.waitEnd || next.waitEnd>next.start || (!next.waitBegin && next.waitEnd))) ||
            (withSource && !event.Number(next.screenSourceId)) ||
            (withDpc && (!event.Number(next.dpc.stream) || !event.Number(next.dpc.ordinal) ||
                !event.Number(next.dpc.frame) || !event.Number(next.dpc.priorScan) ||
                !event.Number(next.dpc.prior) || next.dpc.priorScan>2 ||
                (next.dpc.stream ? (!next.dpc.ordinal || next.screenSourceId==UINT32_MAX ||
                    next.dpc.prior>=next.screen || (next.dpc.ordinal==1)!=(next.dpc.prior==0)) :
                    (next.dpc.ordinal || next.dpc.frame || next.dpc.priorScan || next.dpc.prior)))) ||
            !event.End() || next.start>INT64_MAX ||
            next.screen>INT64_MAX || next.disposition>2) return false;
    } else if(error.Word("ERROR")) {
        next.kind=Kind::Error;
        if(!error.Number(next.status) || !error.End()) return false;
    } else return false;
    out=next; return true;
}
}

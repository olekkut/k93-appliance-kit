/*
 * K93MIDIClient.m
 * K93ApplianceKit - CoreMIDI MIDINetworkSession (rtpMIDI) + local USB CCK MIDI
 * endpoints + pure-C99 UDP OSC (/path + i/f/s typetag) encoder/decoder helpers.
 */

#import "audio/K93MIDIClient.h"
#import <CoreMIDI/MIDINetworkSession.h>

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

/* =========================================================================
 * Pure-C99 OSC 1.0 Encoder & Decoder (/path + i/f/s typetags)
 * ========================================================================= */

static size_t k93_osc_padded_len(size_t str_len) {
    /* OSC strings require at least one NUL terminator, padded to 4-byte boundary */
    if (str_len > SIZE_MAX - 4u) {
        return 0u;
    }
    size_t with_nul = str_len + 1u;
    size_t rem = with_nul & 3u;
    return rem ? (with_nul + (4u - rem)) : with_nul;
}

static void k93_write_be32(uint8_t out[4], uint32_t v) {
    out[0] = (uint8_t)((v >> 24) & 0xFFu);
    out[1] = (uint8_t)((v >> 16) & 0xFFu);
    out[2] = (uint8_t)((v >> 8)  & 0xFFu);
    out[3] = (uint8_t)(v         & 0xFFu);
}

static uint32_t k93_read_be32(const uint8_t in[4]) {
    return ((uint32_t)in[0] << 24) |
           ((uint32_t)in[1] << 16) |
           ((uint32_t)in[2] << 8)  |
           ((uint32_t)in[3]);
}

int k93_osc_encode(const char *address,
                   const K93OSCArg *args,
                   size_t arg_count,
                   uint8_t *out,
                   size_t out_cap,
                   size_t *out_len) {
    size_t addr_len;
    size_t addr_padded;
    size_t tag_len;
    size_t tag_padded;
    size_t pos = 0u;
    size_t i;

    if (!address || address[0] != '/' || !out || !out_len) {
        return -1;
    }
    if (arg_count > K93_OSC_MAX_ARGS || (arg_count > 0u && !args)) {
        return -1;
    }

    addr_len = strlen(address);
    if (addr_len == 0u || addr_len >= K93_OSC_MAX_ADDRESS) {
        return -1;
    }
    addr_padded = k93_osc_padded_len(addr_len);
    tag_len = 1u + arg_count; /* ',' + typetags */
    tag_padded = k93_osc_padded_len(tag_len);

    if (addr_padded > out_cap || tag_padded > out_cap - addr_padded) {
        return -2;
    }

    memset(out, 0, addr_padded + tag_padded);
    memcpy(out, address, addr_len);
    pos = addr_padded;

    out[pos] = (uint8_t)',';
    for (i = 0u; i < arg_count; ++i) {
        char tag = (char)args[i].type;
        if (tag != 'i' && tag != 'f' && tag != 's') {
            return -3;
        }
        out[pos + 1u + i] = (uint8_t)tag;
    }
    pos += tag_padded;

    for (i = 0u; i < arg_count; ++i) {
        switch (args[i].type) {
            case K93_OSC_TYPE_INT32: {
                if (out_cap - pos < 4u) return -2;
                k93_write_be32(out + pos, (uint32_t)args[i].value.i);
                pos += 4u;
                break;
            }
            case K93_OSC_TYPE_FLOAT: {
                uint32_t bits = 0u;
                float fv = args[i].value.f;
                if (out_cap - pos < 4u) return -2;
                memcpy(&bits, &fv, sizeof(bits));
                k93_write_be32(out + pos, bits);
                pos += 4u;
                break;
            }
            case K93_OSC_TYPE_STRING: {
                const char *s = args[i].value.s ? args[i].value.s : "";
                size_t slen = strlen(s);
                size_t spadded = k93_osc_padded_len(slen);
                if (spadded == 0u || spadded > out_cap - pos) return -2;
                memset(out + pos, 0, spadded);
                if (slen > 0u) {
                    memcpy(out + pos, s, slen);
                }
                pos += spadded;
                break;
            }
            default:
                return -3;
        }
    }

    *out_len = pos;
    return 0;
}

static int k93_osc_read_string(const uint8_t *data,
                               size_t len,
                               size_t *io_pos,
                               const char **out_ptr,
                               size_t *out_slen) {
    size_t start = *io_pos;
    size_t cur = start;
    size_t padded;

    while (cur < len && data[cur] != 0u) {
        cur++;
    }
    if (cur >= len) {
        return -1; /* Missing NUL terminator */
    }
    padded = k93_osc_padded_len(cur - start);
    if (padded == 0u || padded > len - start) {
        return -1; /* Missing 4-byte padding or overflow */
    }
    *out_ptr = (const char *)(data + start);
    *out_slen = cur - start;
    *io_pos = start + padded;
    return 0;
}

int k93_osc_decode(const uint8_t *data,
                   size_t len,
                   K93OSCMessage *out_msg,
                   char *string_buf,
                   size_t string_buf_cap) {
    size_t pos = 0u;
    const char *addr_ptr = NULL;
    size_t addr_len = 0u;
    const char *tag_ptr = NULL;
    size_t tag_len = 0u;
    size_t sbuf_pos = 0u;
    size_t i;

    if (!data || len < 4u || (len & 3u) != 0u || !out_msg) {
        return -1;
    }
    memset(out_msg, 0, sizeof(*out_msg));

    if (k93_osc_read_string(data, len, &pos, &addr_ptr, &addr_len) != 0) {
        return -2;
    }
    if (addr_len == 0u || addr_ptr[0] != '/' || addr_len >= K93_OSC_MAX_ADDRESS) {
        return -2;
    }
    memcpy(out_msg->address, addr_ptr, addr_len);
    out_msg->address[addr_len] = '\0';

    if (pos >= len) {
        /* Address-only message without typetags */
        return 0;
    }

    if (k93_osc_read_string(data, len, &pos, &tag_ptr, &tag_len) != 0) {
        return -3;
    }
    if (tag_len == 0u || tag_ptr[0] != ',') {
        return -3;
    }

    out_msg->arg_count = tag_len - 1u;
    if (out_msg->arg_count > K93_OSC_MAX_ARGS) {
        return -4;
    }

    for (i = 0u; i < out_msg->arg_count; ++i) {
        char tag = tag_ptr[1u + i];
        if (tag == 'i') {
            if (len - pos < 4u) return -5;
            out_msg->args[i].type = K93_OSC_TYPE_INT32;
            out_msg->args[i].value.i = (int32_t)k93_read_be32(data + pos);
            pos += 4u;
        } else if (tag == 'f') {
            uint32_t bits;
            float fv = 0.0f;
            if (len - pos < 4u) return -5;
            bits = k93_read_be32(data + pos);
            memcpy(&fv, &bits, sizeof(fv));
            out_msg->args[i].type = K93_OSC_TYPE_FLOAT;
            out_msg->args[i].value.f = fv;
            pos += 4u;
        } else if (tag == 's') {
            const char *sptr = NULL;
            size_t slen = 0u;
            if (k93_osc_read_string(data, len, &pos, &sptr, &slen) != 0) {
                return -5;
            }
            if (!string_buf || sbuf_pos >= string_buf_cap || slen >= string_buf_cap - sbuf_pos) {
                return -6;
            }
            memcpy(string_buf + sbuf_pos, sptr, slen);
            string_buf[sbuf_pos + slen] = '\0';
            out_msg->args[i].type = K93_OSC_TYPE_STRING;
            out_msg->args[i].value.s = string_buf + sbuf_pos;
            sbuf_pos += slen + 1u;
        } else {
            return -4;
        }
    }

    return 0;
}

/* =========================================================================
 * K93MIDIClient (CoreMIDI rtpMIDI + USB CCK + UDP OSC)
 * ========================================================================= */

static NSString * const kK93MIDIErrorDomain = @"K93MIDIClientErrorDomain";

@interface K93MIDICallbackBox : NSObject
@property (atomic, weak) K93MIDIClient *client;
@end

@implementation K93MIDICallbackBox
@end

@interface K93MIDIClient ()
@property (nonatomic, copy) NSString *clientName;
@property (nonatomic, assign, readwrite, getter=isRunning) BOOL running;
@property (nonatomic, assign, readwrite, getter=isNetworkSessionEnabled) BOOL networkSessionEnabled;
@property (nonatomic, assign, readwrite) uint16_t oscListenPort;
@property (nonatomic, assign, readwrite, getter=isOSCListening) BOOL oscListening;
@property (nonatomic, strong) dispatch_queue_t oscQueue;
@property (nonatomic, strong) dispatch_source_t oscReadSource;
@property (nonatomic, strong) NSMutableDictionary<NSNumber *, NSString *> *endpointNameCache;
@end

static void k93MIDIReadProc(const MIDIPacketList *pktlist,
                            void *readProcRefCon,
                            void *srcConnRefCon);

static void k93MIDINotifyProc(const MIDINotification *message, void *refCon);

@implementation K93MIDIClient {
    MIDIClientRef _midiClient;
    MIDIPortRef   _inputPort;
    MIDIPortRef   _outputPort;
    void         *_callbackBoxRef;
    int           _oscSocketFD;
    NSLock       *_cbLock;
    void (^_onMIDIBytes)(NSData *bytes, NSString *sourceName);
    void (^_onOSCMessage)(NSString *address, NSArray *arguments, NSString *senderHost);
}

@synthesize onMIDIBytes = _onMIDIBytes;
@synthesize onOSCMessage = _onOSCMessage;

- (instancetype)init {
    return [self initWithClientName:@"K93ApplianceMIDI"];
}

- (instancetype)initWithClientName:(NSString *)clientName {
    self = [super init];
    if (!self) {
        return nil;
    }
    _clientName = (clientName.length > 0) ? [clientName copy] : @"K93ApplianceMIDI";
    _oscSocketFD = -1;
    _cbLock = [[NSLock alloc] init];
    _endpointNameCache = [NSMutableDictionary dictionary];
    return self;
}

- (void (^)(NSData *, NSString *))onMIDIBytes {
    [_cbLock lock];
    void (^cb)(NSData *, NSString *) = _onMIDIBytes;
    [_cbLock unlock];
    return cb;
}

- (void)setOnMIDIBytes:(void (^)(NSData *, NSString *))onMIDIBytes {
    void (^copied)(NSData *, NSString *) = [onMIDIBytes copy];
    [_cbLock lock];
    _onMIDIBytes = copied;
    [_cbLock unlock];
}

- (void (^)(NSString *, NSArray *, NSString *))onOSCMessage {
    [_cbLock lock];
    void (^cb)(NSString *, NSArray *, NSString *) = _onOSCMessage;
    [_cbLock unlock];
    return cb;
}

- (void)setOnOSCMessage:(void (^)(NSString *, NSArray *, NSString *))onOSCMessage {
    void (^copied)(NSString *, NSArray *, NSString *) = [onOSCMessage copy];
    [_cbLock lock];
    _onOSCMessage = copied;
    [_cbLock unlock];
}

- (NSError *)errorWithCode:(NSInteger)code reason:(NSString *)reason {
    return [NSError errorWithDomain:kK93MIDIErrorDomain
                               code:code
                           userInfo:@{ NSLocalizedDescriptionKey: reason ?: @"MIDI/OSC error" }];
}

+ (NSString *)nameForMIDIObject:(MIDIObjectRef)obj {
    if (obj == 0) {
        return @"Unknown";
    }
    CFStringRef nameRef = NULL;
    OSStatus status = MIDIObjectGetStringProperty(obj, kMIDIPropertyDisplayName, &nameRef);
    if (status != noErr || !nameRef) {
        status = MIDIObjectGetStringProperty(obj, kMIDIPropertyName, &nameRef);
    }
    if (status == noErr && nameRef) {
        NSString *res = (__bridge_transfer NSString *)nameRef;
        return res;
    }
    return @"MIDI Endpoint";
}

- (BOOL)startMIDIWithNetworkSession:(BOOL)enableRtpMIDI error:(NSError **)error {
    if (_running && _midiClient != 0) {
        return YES;
    }

    if (enableRtpMIDI) {
        MIDINetworkSession *netSession = [MIDINetworkSession defaultSession];
        netSession.enabled = YES;
        netSession.connectionPolicy = MIDINetworkConnectionPolicy_Anyone;
        _networkSessionEnabled = netSession.isEnabled;
    }

    K93MIDICallbackBox *box = [[K93MIDICallbackBox alloc] init];
    box.client = self;
    void *boxRef = (__bridge_retained void *)box;

    OSStatus status = MIDIClientCreate((__bridge CFStringRef)_clientName,
                                       k93MIDINotifyProc,
                                       boxRef,
                                       &_midiClient);
    if (status != noErr || _midiClient == 0) {
        K93MIDICallbackBox *drop = (__bridge_transfer K93MIDICallbackBox *)boxRef;
        drop.client = nil;
        if (error) {
            *error = [self errorWithCode:(NSInteger)status
                                  reason:[NSString stringWithFormat:@"MIDIClientCreate failed (%ld)",
                                          (long)status]];
        }
        return NO;
    }
    _callbackBoxRef = boxRef;

    status = MIDIInputPortCreate(_midiClient,
                                 CFSTR("K93MIDIInput"),
                                 k93MIDIReadProc,
                                 boxRef,
                                 &_inputPort);
    if (status != noErr) {
        [self stopMIDI];
        if (error) {
            *error = [self errorWithCode:(NSInteger)status reason:@"MIDIInputPortCreate failed"];
        }
        return NO;
    }

    status = MIDIOutputPortCreate(_midiClient,
                                  CFSTR("K93MIDIOutput"),
                                  &_outputPort);
    if (status != noErr) {
        [self stopMIDI];
        if (error) {
            *error = [self errorWithCode:(NSInteger)status reason:@"MIDIOutputPortCreate failed"];
        }
        return NO;
    }

    _running = YES;
    [self refreshEndpoints];
    return YES;
}

- (void)refreshEndpoints {
    if (!_running || _inputPort == 0) {
        return;
    }
    NSMutableDictionary<NSNumber *, NSString *> *freshCache = [NSMutableDictionary dictionary];
    ItemCount count = MIDIGetNumberOfSources();
    for (ItemCount i = 0; i < count; ++i) {
        MIDIEndpointRef src = MIDIGetSource(i);
        if (src != 0) {
            MIDIPortConnectSource(_inputPort, src, (void *)(uintptr_t)src);
            NSString *name = [[self class] nameForMIDIObject:src];
            freshCache[@((uint32_t)src)] = name ?: @"MIDI Endpoint";
        }
    }
    [_cbLock lock];
    _endpointNameCache = freshCache;
    [_cbLock unlock];
}

- (void)stopMIDI {
    _running = NO;
    if (_inputPort != 0) {
        MIDIPortDispose(_inputPort);
        _inputPort = 0;
    }
    if (_outputPort != 0) {
        MIDIPortDispose(_outputPort);
        _outputPort = 0;
    }
    if (_midiClient != 0) {
        MIDIClientDispose(_midiClient);
        _midiClient = 0;
    }
    if (_callbackBoxRef != NULL) {
        K93MIDICallbackBox *box = (__bridge_transfer K93MIDICallbackBox *)_callbackBoxRef;
        box.client = nil;
        _callbackBoxRef = NULL;
    }
}

- (NSArray *)sourceNames {
    NSMutableArray *names = [NSMutableArray array];
    ItemCount count = MIDIGetNumberOfSources();
    for (ItemCount i = 0; i < count; ++i) {
        [names addObject:[[self class] nameForMIDIObject:MIDIGetSource(i)]];
    }
    return names;
}

- (NSArray *)destinationNames {
    NSMutableArray *names = [NSMutableArray array];
    ItemCount count = MIDIGetNumberOfDestinations();
    for (ItemCount i = 0; i < count; ++i) {
        [names addObject:[[self class] nameForMIDIObject:MIDIGetDestination(i)]];
    }
    return names;
}

- (BOOL)sendRawMIDIBytes:(const uint8_t *)bytes length:(size_t)length {
    if (!_running || _outputPort == 0 || !bytes || length == 0u || length > 256u) {
        return NO;
    }

    /* ARMv7 requires >= 4-byte alignment for MIDIPacketList / MIDIPacket */
    union {
        MIDIPacketList list;
        uint64_t       align[64];
    } pktStorage;
    MIDIPacketList *pktList = &pktStorage.list;
    MIDIPacket *pkt = MIDIPacketListInit(pktList);
    pkt = MIDIPacketListAdd(pktList, sizeof(pktStorage), pkt, 0, (ByteCount)length, bytes);
    if (pkt == NULL) {
        return NO;
    }

    ItemCount destCount = MIDIGetNumberOfDestinations();
    BOOL sentAny = NO;
    for (ItemCount i = 0; i < destCount; ++i) {
        MIDIEndpointRef dst = MIDIGetDestination(i);
        if (dst != 0) {
            if (MIDISend(_outputPort, dst, pktList) == noErr) {
                sentAny = YES;
            }
        }
    }
    return sentAny;
}

- (BOOL)sendNoteOnChannel:(uint8_t)channel note:(uint8_t)note velocity:(uint8_t)velocity {
    uint8_t msg[3] = {
        (uint8_t)(0x90u | (channel & 0x0Fu)),
        (uint8_t)(note & 0x7Fu),
        (uint8_t)(velocity & 0x7Fu)
    };
    return [self sendRawMIDIBytes:msg length:3u];
}

- (BOOL)sendNoteOffChannel:(uint8_t)channel note:(uint8_t)note velocity:(uint8_t)velocity {
    uint8_t msg[3] = {
        (uint8_t)(0x80u | (channel & 0x0Fu)),
        (uint8_t)(note & 0x7Fu),
        (uint8_t)(velocity & 0x7Fu)
    };
    return [self sendRawMIDIBytes:msg length:3u];
}

- (BOOL)sendControlChangeChannel:(uint8_t)channel controller:(uint8_t)controller value:(uint8_t)value {
    uint8_t msg[3] = {
        (uint8_t)(0xB0u | (channel & 0x0Fu)),
        (uint8_t)(controller & 0x7Fu),
        (uint8_t)(value & 0x7Fu)
    };
    return [self sendRawMIDIBytes:msg length:3u];
}

- (void)handleIncomingMIDIPacketList:(const MIDIPacketList *)pktlist
                          sourceRef:(MIDIEndpointRef)srcRef {
    if (!pktlist || !_running) {
        return;
    }
    void (^cb)(NSData *, NSString *) = self.onMIDIBytes;
    if (!cb) {
        return;
    }

    NSString *srcName = nil;
    [_cbLock lock];
    srcName = _endpointNameCache[@((uint32_t)srcRef)];
    [_cbLock unlock];
    if (!srcName) {
        srcName = @"MIDI Endpoint";
    }
    const MIDIPacket *pkt = &pktlist->packet[0];
    for (UInt32 i = 0u; i < pktlist->numPackets; ++i) {
        if (pkt->length > 0u) {
            @autoreleasepool {
                NSData *data = [NSData dataWithBytes:pkt->data length:pkt->length];
                cb(data, srcName);
            }
        }
        pkt = MIDIPacketNext(pkt);
    }
}

/* =========================================================================
 * UDP OSC Networking
 * ========================================================================= */

- (BOOL)startOSCListenerOnPort:(uint16_t)port error:(NSError **)error {
    [self stopOSCListener];

    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) {
        if (error) {
            *error = [self errorWithCode:errno reason:@"Failed to create OSC UDP socket"];
        }
        return NO;
    }
    (void)fcntl(fd, F_SETFD, FD_CLOEXEC);

    int reuse = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons(port);

    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        int err = errno;
        close(fd);
        if (error) {
            *error = [self errorWithCode:err reason:@"Failed to bind OSC UDP socket"];
        }
        return NO;
    }

    socklen_t addrLen = sizeof(addr);
    if (getsockname(fd, (struct sockaddr *)&addr, &addrLen) == 0) {
        _oscListenPort = ntohs(addr.sin_port);
    } else {
        _oscListenPort = port;
    }

    _oscSocketFD = fd;
    _oscQueue = dispatch_queue_create("org.olekkut.k93.midi.osc", DISPATCH_QUEUE_SERIAL);
    _oscReadSource = dispatch_source_create(DISPATCH_SOURCE_TYPE_READ,
                                            (uintptr_t)fd,
                                            0,
                                            _oscQueue);

    __weak typeof(self) weakSelf = self;
    dispatch_source_set_event_handler(_oscReadSource, ^{
        @autoreleasepool {
            [weakSelf drainOSCSocket];
        }
    });
    dispatch_source_set_cancel_handler(_oscReadSource, ^{
        close(fd);
    });
    dispatch_resume(_oscReadSource);
    _oscListening = YES;
    return YES;
}

- (void)drainOSCSocket {
    if (_oscSocketFD < 0 || !_oscListening) {
        return;
    }
    uint8_t buf[2048];
    struct sockaddr_in sender;
    socklen_t senderLen = sizeof(sender);

    ssize_t n = recvfrom(_oscSocketFD, buf, sizeof(buf), MSG_DONTWAIT,
                         (struct sockaddr *)&sender, &senderLen);
    if (n <= 0) {
        return;
    }

    K93OSCMessage msg;
    char strBuf[1024];
    if (k93_osc_decode(buf, (size_t)n, &msg, strBuf, sizeof(strBuf)) != 0) {
        return;
    }

    char ipBuf[INET_ADDRSTRLEN];
    ipBuf[0] = '\0';
    inet_ntop(AF_INET, &sender.sin_addr, ipBuf, sizeof(ipBuf));
    NSString *hostStr = [NSString stringWithUTF8String:ipBuf] ?: @"0.0.0.0";
    NSString *addrStr = [NSString stringWithUTF8String:msg.address] ?: @"/";

    NSMutableArray *argArray = [NSMutableArray arrayWithCapacity:msg.arg_count];
    for (size_t i = 0u; i < msg.arg_count; ++i) {
        switch (msg.args[i].type) {
            case K93_OSC_TYPE_INT32:
                [argArray addObject:@(msg.args[i].value.i)];
                break;
            case K93_OSC_TYPE_FLOAT:
                [argArray addObject:@(msg.args[i].value.f)];
                break;
            case K93_OSC_TYPE_STRING:
                [argArray addObject:([NSString stringWithUTF8String:msg.args[i].value.s ?: ""] ?: @"")];
                break;
        }
    }

    void (^cb)(NSString *, NSArray *, NSString *) = self.onOSCMessage;
    if (cb) {
        cb(addrStr, argArray, hostStr);
    }
}

- (void)stopOSCListener {
    _oscListening = NO;
    _oscListenPort = 0;
    if (_oscReadSource) {
        dispatch_source_cancel(_oscReadSource);
        _oscReadSource = nil;
        _oscSocketFD = -1; /* Closed in cancel handler */
    } else if (_oscSocketFD >= 0) {
        close(_oscSocketFD);
        _oscSocketFD = -1;
    }
    _oscQueue = nil;
}

- (BOOL)sendOSCAddress:(NSString *)address
                  args:(const K93OSCArg *)args
                 count:(size_t)count
                toHost:(NSString *)host
                  port:(uint16_t)port
                 error:(NSError **)error {
    if (!address || address.length == 0 || !host || host.length == 0 || port == 0) {
        if (error) {
            *error = [self errorWithCode:-1 reason:@"Invalid OSC destination or address"];
        }
        return NO;
    }

    uint8_t pkt[2048];
    size_t pktLen = 0u;
    int rc = k93_osc_encode([address UTF8String], args, count, pkt, sizeof(pkt), &pktLen);
    if (rc != 0 || pktLen == 0u) {
        if (error) {
            *error = [self errorWithCode:rc reason:@"Failed to encode OSC packet"];
        }
        return NO;
    }

    struct sockaddr_in dst;
    memset(&dst, 0, sizeof(dst));
    dst.sin_family = AF_INET;
    dst.sin_port = htons(port);

    if (inet_pton(AF_INET, [host UTF8String], &dst.sin_addr) != 1) {
        struct addrinfo hints;
        struct addrinfo *res = NULL;
        memset(&hints, 0, sizeof(hints));
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_DGRAM;
        if (getaddrinfo([host UTF8String], NULL, &hints, &res) != 0 || !res) {
            if (error) {
                *error = [self errorWithCode:-2 reason:@"Failed to resolve OSC host"];
            }
            return NO;
        }
        struct sockaddr_in resolvedAddr;
        memcpy(&resolvedAddr, res->ai_addr, sizeof(resolvedAddr));
        dst.sin_addr = resolvedAddr.sin_addr;
        freeaddrinfo(res);
    }

    /* Dedicated transient UDP socket avoids FD races / double-close with listener */
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) {
        if (error) {
            *error = [self errorWithCode:errno reason:@"Failed to open UDP socket for OSC send"];
        }
        return NO;
    }
    (void)fcntl(fd, F_SETFD, FD_CLOEXEC);

    ssize_t sent = sendto(fd, pkt, pktLen, 0, (struct sockaddr *)&dst, sizeof(dst));
    int sendErr = errno;
    close(fd);

    if (sent != (ssize_t)pktLen) {
        if (error) {
            *error = [self errorWithCode:sendErr reason:@"Failed to send UDP OSC packet"];
        }
        return NO;
    }
    return YES;
}

- (void)invalidate {
    [self stopMIDI];
    [self stopOSCListener];
    self.onMIDIBytes = nil;
    self.onOSCMessage = nil;
}

- (void)dealloc {
    [self invalidate];
}

@end

static void k93MIDIReadProc(const MIDIPacketList *pktlist,
                            void *readProcRefCon,
                            void *srcConnRefCon) {
    @autoreleasepool {
        K93MIDICallbackBox *box = (__bridge K93MIDICallbackBox *)readProcRefCon;
        K93MIDIClient *client = box ? box.client : nil;
        MIDIEndpointRef srcRef = (MIDIEndpointRef)(uintptr_t)srcConnRefCon;
        if (client) {
            [client handleIncomingMIDIPacketList:pktlist sourceRef:srcRef];
        }
    }
}

static void k93MIDINotifyProc(const MIDINotification *message, void *refCon) {
    if (!message || !refCon) {
        return;
    }
    @autoreleasepool {
        if (message->messageID == kMIDIMsgSetupChanged ||
            message->messageID == kMIDIMsgObjectAdded) {
            K93MIDICallbackBox *box = (__bridge K93MIDICallbackBox *)refCon;
            K93MIDIClient *client = box ? box.client : nil;
            if (client) {
                __weak K93MIDIClient *weakClient = client;
                dispatch_async(dispatch_get_main_queue(), ^{
                    [weakClient refreshEndpoints];
                });
            }
        }
    }
}

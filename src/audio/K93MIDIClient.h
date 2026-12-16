/*
 * K93MIDIClient.h
 * K93ApplianceKit - CoreMIDI MIDINetworkSession (rtpMIDI) + local USB CCK MIDI
 * endpoints + pure-C99 UDP OSC (/path + i/f/s typetag) encoder/decoder helpers.
 */

#ifndef K93_MIDI_CLIENT_H
#define K93_MIDI_CLIENT_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define K93_OSC_MAX_ADDRESS 128u
#define K93_OSC_MAX_ARGS    16u

typedef enum K93OSCArgType {
    K93_OSC_TYPE_INT32  = 'i',
    K93_OSC_TYPE_FLOAT  = 'f',
    K93_OSC_TYPE_STRING = 's'
} K93OSCArgType;

typedef struct K93OSCArg {
    K93OSCArgType type;
    union {
        int32_t     i;
        float       f;
        const char *s;
    } value;
} K93OSCArg;

typedef struct K93OSCMessage {
    char      address[K93_OSC_MAX_ADDRESS];
    size_t    arg_count;
    K93OSCArg args[K93_OSC_MAX_ARGS];
} K93OSCMessage;

/*
 * Encodes an OSC 1.0 message (/path + ',' typetags + 4-byte padded big-endian args).
 * Returns 0 on success, negative error code on invalid address/arg/buffer overflow.
 */
int k93_osc_encode(const char *address,
                   const K93OSCArg *args,
                   size_t arg_count,
                   uint8_t *out,
                   size_t out_cap,
                   size_t *out_len);

/*
 * Decodes an OSC 1.0 message into out_msg. String arguments point into
 * string_buf (caller-owned storage of string_buf_cap bytes).
 * Returns 0 on success, negative error code on malformed packet or truncation.
 */
int k93_osc_decode(const uint8_t *data,
                   size_t len,
                   K93OSCMessage *out_msg,
                   char *string_buf,
                   size_t string_buf_cap);

#ifdef __cplusplus
}
#endif

#ifdef __OBJC__
#import <Foundation/Foundation.h>
#import <CoreMIDI/CoreMIDI.h>

@interface K93MIDIClient : NSObject

@property (nonatomic, readonly, getter=isRunning) BOOL running;
@property (nonatomic, readonly, getter=isNetworkSessionEnabled) BOOL networkSessionEnabled;
@property (nonatomic, readonly) uint16_t oscListenPort;
@property (nonatomic, readonly, getter=isOSCListening) BOOL oscListening;

/* Invoked when raw MIDI bytes arrive from any connected USB/Network source. */
@property (nonatomic, copy) void (^onMIDIBytes)(NSData *midiBytes, NSString *sourceName);

/* Invoked when a valid UDP OSC packet is received on the OSC listener socket. */
@property (nonatomic, copy) void (^onOSCMessage)(NSString *address, NSArray *arguments, NSString *senderHost);

- (instancetype)initWithClientName:(NSString *)clientName;

/* Opens CoreMIDI client, input/output ports, and connects all local + network sources. */
- (BOOL)startMIDIWithNetworkSession:(BOOL)enableRtpMIDI error:(NSError **)error;
- (void)stopMIDI;

/* Re-scans and connects newly attached USB CCK / network MIDI sources. */
- (void)refreshEndpoints;

/* Names of currently discovered CoreMIDI sources and destinations. */
- (NSArray *)sourceNames;
- (NSArray *)destinationNames;

/* Transmit MIDI messages to all connected destinations (USB + rtpMIDI). */
- (BOOL)sendRawMIDIBytes:(const uint8_t *)bytes length:(size_t)length;
- (BOOL)sendNoteOnChannel:(uint8_t)channel note:(uint8_t)note velocity:(uint8_t)velocity;
- (BOOL)sendNoteOffChannel:(uint8_t)channel note:(uint8_t)note velocity:(uint8_t)velocity;
- (BOOL)sendControlChangeChannel:(uint8_t)channel controller:(uint8_t)controller value:(uint8_t)value;

/* UDP OSC networking */
- (BOOL)startOSCListenerOnPort:(uint16_t)port error:(NSError **)error;
- (void)stopOSCListener;

/* Sends an OSC message with K93OSCArg array via UDP to host:port. */
- (BOOL)sendOSCAddress:(NSString *)address
                  args:(const K93OSCArg *)args
                 count:(size_t)count
                toHost:(NSString *)host
                  port:(uint16_t)port
                 error:(NSError **)error;

/* Stops both CoreMIDI and UDP OSC cleanly. */
- (void)invalidate;

@end
#endif /* __OBJC__ */

#endif /* K93_MIDI_CLIENT_H */

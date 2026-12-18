/*
 * K93ApplianceKit.h
 * K93ApplianceKit v2.0.0 - Universal iPad 2 (iOS 8.4.1 / armv7) Appliance SDK
 *
 * Clean umbrella header exporting all public C99 and Objective-C headers.
 * Pure C99 translation units may safely #include <K93ApplianceKit.h>;
 * Objective-C headers are guarded behind #ifdef __OBJC__.
 */

#ifndef K93_APPLIANCE_KIT_H
#define K93_APPLIANCE_KIT_H

#define K93_APPLIANCE_KIT_VERSION_MAJOR  2
#define K93_APPLIANCE_KIT_VERSION_MINOR  0
#define K93_APPLIANCE_KIT_VERSION_PATCH  0
#define K93_APPLIANCE_KIT_VERSION_STRING "2.0.0"

/* ---- Layer 1: Pure C99 Core Utilities & Deep Telemetry Engine ---- */
#include "core/K93RingBuffer.h"
#include "core/K93JSON.h"
#include "core/K93Crypto.h"
#include "core/K93SQLite.h"
#include "core/K93TelemetryCore.h"

/* ---- Layer 2: Pure C99 Networking, TLS 1.3/STARTTLS, UDP/WOL & Codecs ---- */
#include "net/K93CABundle.h"
#include "net/K93TLSStream.h"
#include "net/K93UDPSocket.h"
#include "net/K93HTTPParser.h"
#include "net/K93SSEParser.h"
#include "net/K93WebSocket.h"
#include "net/K93MQTTClient.h"
#include "net/K93LANServer.h"

/* ---- Layer 3: Pure C99 Design Tokens & Markdown Parser ---- */
#include "ui/K93ThemeTokens.h"
#include "ui/K93MarkdownRenderer.h"

/* ---- Layer 4: Pure C99 Terminal, Framebuffer Math, Video & DSP Engines ---- */
#include "gpu/K93TerminalCore.h"
#include "gpu/K93GLESFramebufferMath.h"
#include "video/K93H264Parser.h"
#include "audio/K93DSP.h"

#ifdef __OBJC__
#import <Foundation/Foundation.h>
#import <UIKit/UIKit.h>

/* ---- Layer 1 (ObjC): Runtime, Memory, Telemetry, SecretStore, Image & Kiosk ---- */
#import "runtime/K93MemoryCoordinator.h"
#import "runtime/K93TelemetryRecorder.h"
#import "runtime/K93SecretStore.h"
#import "runtime/K93ImageDecoder.h"
#import "runtime/K93KioskController.h"
#import "runtime/K93KVStore.h"
#import "runtime/K93PluginRegistry.h"

/* ---- Layer 2 (ObjC): Async GCD Keep-Alive Net Client & Bonjour Discovery ---- */
#import "net/K93NetClient.h"
#import "net/K93LANDiscovery.h"

/* ---- Layer 3 (ObjC): Zero-FBO, Zero-WebKit, Zero-UIAlertController UI ---- */
#import "ui/K93Theme.h"
#import "ui/K93GlassAssetFactory.h"
#import "ui/K93FrostedBackdrop.h"
#import "ui/K93OverlayViewController.h"
#import "ui/K93ApplianceShellViewController.h"
#import "ui/K93KeyboardAccessoryBar.h"
#import "ui/K93RichTextView.h"
#import "ui/K93DashboardGridView.h"
#import "ui/K93DiagnosticsViewController.h"
#import "ui/K93TelemetryInspectorViewController.h"
#import "ui/K93SettingsFormViewController.h"
#import "ui/K93SplitViewController.h"
#import "ui/K93ShortcutHUDView.h"

/* ---- Layer 4 (ObjC): PowerVR GLES2, VideoToolbox & CoreAudio/MIDI ---- */
#import "gpu/K93GLESContext.h"
#import "gpu/K93GLESFramebufferRenderer.h"
#import "gpu/K93GLESTerminalView.h"
#import "gpu/K93GLESNV12Renderer.h"
#import "video/K93H264Decoder.h"
#import "video/K93H264Encoder.h"
#import "audio/K93AudioEngine.h"
#import "audio/K93MIDIClient.h"
#endif /* __OBJC__ */

#endif /* K93_APPLIANCE_KIT_H */

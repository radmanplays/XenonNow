// Offer parsing and answer building for GeForce NOW's WebRTC session. The NVST blob follows OpenNOW-vita
// (MPL-2.0, src/gfn/sdp.rs).
#include "sdp.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if !defined(_MSC_VER)
#define _snprintf snprintf
#define _vsnprintf vsnprintf
#endif

static std::vector<std::string> Lines(const std::string& text) {
	std::vector<std::string> lines;
	size_t p = 0;
	while (p < text.size()) {
		size_t end = text.find('\n', p);
		std::string line = text.substr(p, end == std::string::npos ? std::string::npos : end - p);
		if (!line.empty() && line[line.size() - 1] == '\r')
			line.erase(line.size() - 1);
		lines.push_back(line);
		if (end == std::string::npos)
			break;
		p = end + 1;
	}
	return lines;
}

static bool StartsWith(const std::string& s, const char* prefix) {
	return s.compare(0, strlen(prefix), prefix) == 0;
}

static std::string Format(const char* format, ...) {
	char text[1024];
	va_list args;
	va_start(args, format);
	int length = _vsnprintf(text, sizeof(text) - 1, format, args);
	va_end(args);
	if (length < 0)
		length = sizeof(text) - 1;
	text[length] = 0;
	return text;
}

bool ParseOffer(const std::string& sdp, Offer& offer, std::string& error) {
	offer.port = 0;
	offer.videoPt = offer.rtxPt = offer.audioPt = -1;
	offer.twccId = 0;
	offer.riThresholdMs = 300;
	offer.riHidMask = "4294967295";
	offer.riGamepadMask = "15";
	offer.riHidPrMask = "4294967295";

	std::vector<std::string> lines = Lines(sdp);
	// H.264 payload types and their profile, RTX types and what they repair
	std::vector<int> h264, rtx, rtxApt;   // rtx[i] repairs rtxApt[i]
	std::vector<std::string> h264Fmtp;
	for (size_t i = 0; i < lines.size(); i++) {
		const std::string& line = lines[i];
		if (StartsWith(line, "a=ice-ufrag:") && offer.ufrag.empty())
			offer.ufrag = line.substr(12);
		else if (StartsWith(line, "a=ice-pwd:") && offer.pwd.empty())
			offer.pwd = line.substr(10);
		else if (StartsWith(line, "a=fingerprint:sha-256 ") && offer.fingerprint.empty())
			offer.fingerprint = line.substr(22);
		else if (StartsWith(line, "m=")) {
			size_t space = line.find(' ');
			offer.kinds.push_back(line.substr(2, space - 2));
			offer.mids.push_back("");
			offer.directions.push_back("sendrecv");
			if (!offer.port)
				offer.port = atoi(line.c_str() + space + 1);
		} else if (StartsWith(line, "a=mid:") && !offer.mids.empty())
			offer.mids.back() = line.substr(6);
		else if ((line == "a=sendrecv" || line == "a=sendonly" || line == "a=recvonly" || line == "a=inactive") &&
			!offer.directions.empty())
			offer.directions.back() = line.substr(2);
		else if (StartsWith(line, "a=rtpmap:")) {
			int pt = atoi(line.c_str() + 9);
			std::string codec = line.substr(line.find(' ') + 1);
			if (StartsWith(codec, "H264/"))
				h264.push_back(pt);
			else if (StartsWith(codec, "opus/") && offer.audioPt < 0)
				offer.audioPt = pt;
		} else if (StartsWith(line, "a=fmtp:")) {
			int pt = atoi(line.c_str() + 7);
			std::string params = line.substr(line.find(' ') + 1);
			size_t apt = params.find("apt=");
			if (apt != std::string::npos) {
				rtx.push_back(pt);
				rtxApt.push_back(atoi(params.c_str() + apt + 4));
			} else {
				for (size_t j = 0; j < h264.size(); j++)
					if (h264[j] == pt)
						h264Fmtp.push_back(Format("%d %s", pt, params.c_str()));
			}
		} else if (StartsWith(line, "a=extmap:") && line.find("transport-wide-cc-extensions") != std::string::npos) {
			if (!offer.twccId)
				offer.twccId = atoi(line.c_str() + 9);
		} else if (StartsWith(line, "a=ri.partialReliableThresholdMs:")) {
			int value = atoi(line.c_str() + 33);
			if (value > 0)
				offer.riThresholdMs = value < 5000 ? value : 5000;
		} else if (StartsWith(line, "a=ri.hidDeviceMask:")) {
			offer.riHidMask = line.substr(19);
		} else if (StartsWith(line, "a=ri.enablePartiallyReliableTransferGamepad:")) {
			offer.riGamepadMask = line.substr(44);
		} else if (StartsWith(line, "a=ri.enablePartiallyReliableTransferHid:")) {
			offer.riHidPrMask = line.substr(40);
		}
	}

	// Constrained Baseline first, it's what the console will decode, plain Baseline otherwise
	static const char* profiles[] = { "profile-level-id=42e0", "profile-level-id=4200" };
	for (int p = 0; p < 2 && offer.videoPt < 0; p++)
		for (size_t j = 0; j < h264Fmtp.size(); j++)
			if (h264Fmtp[j].find(profiles[p]) != std::string::npos && h264Fmtp[j].find("packetization-mode=1") != std::string::npos) {
				offer.videoPt = atoi(h264Fmtp[j].c_str());
				offer.videoFmtp = h264Fmtp[j].substr(h264Fmtp[j].find(' ') + 1);
				break;
			}
	for (size_t j = 0; j < rtxApt.size(); j++)
		if (rtxApt[j] == offer.videoPt)
			offer.rtxPt = rtx[j];

	if (offer.ufrag.empty() || offer.pwd.empty() || offer.fingerprint.empty())
		error = "the offer has no ICE credentials or DTLS fingerprint";
	else if (!offer.port)
		error = "the offer has no media port";
	else if (offer.videoPt < 0)
		error = "the offer has no H.264 Baseline video";
	else
		return true;
	return false;
}

static const char* AnswerDirection(const std::string& offered) {
	if (offered == "sendonly")
		return "recvonly";
	if (offered == "sendrecv")
		return "recvonly";
	return "inactive";
}

std::string BuildAnswer(const Offer& offer, const Answer& answer) {
	unsigned int session[2];
	session[0] = rand() ^ (rand() << 15);
	session[1] = rand() ^ (rand() << 15);
	std::string bundle;
	for (size_t i = 0; i < offer.mids.size(); i++)
		bundle += " " + offer.mids[i];
	std::string sdp = Format("v=0\r\no=- %u%u 2 IN IP4 127.0.0.1\r\ns=-\r\nt=0 0\r\na=group:BUNDLE%s\r\na=msid-semantic: WMS\r\n",
		session[0] % 100000000, session[1] % 100000000, bundle.c_str());
	std::string transport = Format("c=IN IP4 0.0.0.0\r\na=ice-ufrag:%s\r\na=ice-pwd:%s\r\na=ice-options:trickle\r\n"
		"a=fingerprint:sha-256 %s\r\na=setup:active\r\n", answer.ufrag.c_str(), answer.pwd.c_str(), answer.fingerprint.c_str());

	// Transport-wide congestion control: the server's bandwidth estimate runs on our arrival time feedback
	std::string twcc = offer.twccId ? Format("a=extmap:%d %s\r\n", offer.twccId,
		"http://www.ietf.org/id/draft-holmer-rmcat-transport-wide-cc-extensions-01") : std::string();
	bool videoDone = false, audioDone = false;
	for (size_t i = 0; i < offer.kinds.size(); i++) {
		const std::string& kind = offer.kinds[i];
		const std::string& mid = offer.mids[i];
		if (kind == "video" && !videoDone) {
			videoDone = true;
			std::string types = Format("%d", offer.videoPt);
			if (offer.rtxPt >= 0)
				types += Format(" %d", offer.rtxPt);
			sdp += "m=video 9 UDP/TLS/RTP/SAVPF " + types + "\r\n" + Format("b=AS:%d\r\n", answer.maxKbps) + transport;
			sdp += Format("a=mid:%s\r\na=%s\r\n", mid.c_str(), AnswerDirection(offer.directions[i])) + twcc;
			sdp += "a=rtcp-mux\r\na=rtcp-rsize\r\n";
			sdp += Format("a=rtpmap:%d H264/90000\r\na=rtcp-fb:%d nack\r\na=rtcp-fb:%d nack pli\r\na=fmtp:%d %s\r\n",
				offer.videoPt, offer.videoPt, offer.videoPt, offer.videoPt, offer.videoFmtp.c_str());
			if (offer.twccId)
				sdp += Format("a=rtcp-fb:%d transport-cc\r\n", offer.videoPt);
			if (offer.rtxPt >= 0)
				sdp += Format("a=rtpmap:%d rtx/90000\r\na=fmtp:%d apt=%d\r\n", offer.rtxPt, offer.rtxPt, offer.videoPt);
		} else if (kind == "audio" && offer.audioPt >= 0) {
			// The first audio line is the game's sound, a later one is the microphone
			const char* direction = audioDone ? "inactive" : AnswerDirection(offer.directions[i]);
			audioDone = true;
			sdp += Format("m=audio 9 UDP/TLS/RTP/SAVPF %d\r\nb=AS:256\r\n", offer.audioPt) + transport;
			sdp += Format("a=mid:%s\r\na=%s\r\n", mid.c_str(), direction) + twcc;
			sdp += Format("a=rtcp-mux\r\na=rtpmap:%d opus/48000/2\r\na=fmtp:%d minptime=10;useinbandfec=1;stereo=1\r\n",
				offer.audioPt, offer.audioPt);
			if (offer.twccId)
				sdp += Format("a=rtcp-fb:%d transport-cc\r\n", offer.audioPt);
		} else if (kind == "application") {
			sdp += "m=application 9 UDP/DTLS/SCTP webrtc-datachannel\r\n" + transport;
			sdp += Format("a=mid:%s\r\na=sctp-port:5000\r\na=max-message-size:262144\r\n", mid.c_str());
		} else {
			// Anything else is turned down with port 0
			sdp += Format("m=%s 0 UDP/TLS/RTP/SAVPF 0\r\nc=IN IP4 0.0.0.0\r\na=mid:%s\r\na=inactive\r\n", kind.c_str(), mid.c_str());
		}
	}
	return sdp;
}

std::string BuildNvstSdp(const Offer& offer, const Answer& a) {
	// The server's bandwidth estimate may go down to a quarter of the ceiling, so a weak link (the console's Wi-Fi)
	// gets a blurrier picture instead of lost packets and stutter
	int minKbps = a.maxKbps * 25 / 100;
	if (minKbps < 1000)
		minKbps = 1000;
	if (minKbps > a.maxKbps)
		minKbps = a.maxKbps;
	int initialKbps = a.maxKbps * 75 / 100;
	if (initialKbps < minKbps)
		initialKbps = minKbps;
	std::string sdp = Format("v=0\r\no=SdpTest test_id_13 14 IN IPv4 127.0.0.1\r\ns=-\r\nt=0 0\r\n"
		"a=general.icePassword:%s\r\na=general.iceUserNameFragment:%s\r\na=general.dtlsFingerprint:%s\r\n",
		a.pwd.c_str(), a.ufrag.c_str(), a.fingerprint.c_str());
	sdp += "m=video 0 RTP/AVP\r\na=msid:fbc-video-0\r\n"
		"a=vqos.fec.rateDropWindow:10\r\na=vqos.fec.minRequiredFecPackets:2\r\na=vqos.drc.minRequiredBitrateCheckEnabled:1\r\n"
		"a=vqos.fec.repairMinPercent:6\r\na=vqos.fec.repairPercent:8\r\na=vqos.fec.repairMaxPercent:30\r\n"
		"a=vqos.dynamicStreamingMode:0\r\na=vqos.drc.enable:0\r\na=vqos.dfc.enable:0\r\na=vqos.dfc.adjustResAndFps:0\r\n"
		"a=vqos.resControl.cpmRtc.enable:0\r\na=vqos.resControl.cpmRtc.featureMask:0\r\n"
		"a=vqos.resControl.cpmRtc.minResolutionPercent:100\r\na=vqos.resControl.cpmRtc.resolutionChangeHoldonMs:999999\r\n"
		"a=vqos.drc.qpMaxResThresholdAdj:4\r\na=vqos.grc.qpMaxResThresholdAdj:4\r\na=vqos.drc.iirFilterFactor:100\r\n"
		"a=vqos.grc.enable:0\r\n";
	sdp += Format("a=vqos.grc.maximumBitrateKbps:%d\r\n", a.maxKbps);
	sdp += "a=vqos.adjustStreamingFpsDuringOutOfFocus:1\r\na=vqos.resControl.cpmRtc.ignoreOutOfFocusWindowState:1\r\n"
		"a=vqos.resControl.perfHistory.rtcIgnoreOutOfFocusWindowState:1\r\na=video.dx9EnableNv12:1\r\na=video.dx9EnableHdr:1\r\n"
		"a=vqos.qpg.enable:1\r\na=vqos.resControl.qp.qpg.featureSetting:7\r\na=bwe.useOwdCongestionControl:1\r\n"
		"a=video.enableRtpNack:1\r\na=vqos.bw.txRxLag.minFeedbackTxDeltaMs:200\r\na=vqos.drc.bitrateIirFilterFactor:18\r\n"
		"a=video.packetSize:1140\r\na=video.rtpNackQueueLength:1024\r\na=video.rtpNackQueueMaxPackets:512\r\n"
		"a=video.rtpNackMaxPacketCount:25\r\na=packetPacing.numGroups:6\r\na=packetPacing.minNumPacketsPerGroup:10\r\n"
		"a=packetPacing.minNumPacketsFrame:10\r\na=packetPacing.maxDelayUs:1250\r\na=video.mapRtpTimestampsToFrames:1\r\n"
		"a=video.encoderCscMode:3\r\na=video.dynamicRangeMode:0\r\na=video.bitDepth:8\r\na=video.scalingFeature1:0\r\n"
		"a=video.prefilterParams.prefilterModel:0\r\na=vqos.bllFec.enable:0\r\n";
	sdp += Format("a=video.clientViewportWd:%d\r\na=video.clientViewportHt:%d\r\na=video.maxFPS:%d\r\n"
		"a=video.maxNumReferenceFrames:4\r\na=video.videoEncoderSlicesPerFrame:%d\r\n"
		"a=video.initialBitrateKbps:%d\r\na=video.initialPeakBitrateKbps:%d\r\n"
		"a=vqos.bw.maximumBitrateKbps:%d\r\na=vqos.bw.minimumBitrateKbps:%d\r\na=vqos.bw.peakBitrateKbps:%d\r\n"
		"a=vqos.bw.serverPeakBitrateKbps:%d\r\n", a.width, a.height, a.fps, a.slices > 0 ? a.slices : 1, initialKbps,
		a.maxKbps, a.maxKbps, minKbps, a.maxKbps, a.maxKbps);
	sdp += "a=vqos.bw.enableBandwidthEstimation:1\r\na=vqos.bw.disableBitrateLimit:0\r\n"
		"m=audio 0 RTP/AVP\r\na=msid:audio\r\nm=application 0 RTP/AVP\r\na=msid:input_1\r\n";
	sdp += Format("a=ri.partialReliableThresholdMs:%d\r\na=ri.hidDeviceMask:%s\r\na=ri.enablePartiallyReliableTransferGamepad:%s\r\n"
		"a=ri.enablePartiallyReliableTransferHid:%s\r\n", offer.riThresholdMs, offer.riHidMask.c_str(),
		offer.riGamepadMask.c_str(), offer.riHidPrMask.c_str());
	return sdp;
}

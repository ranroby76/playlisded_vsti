/*
  ==============================================================================

    NativeMediaPlayer_Apple.mm
    Playlisted2 Engine

    This file must be compiled with ARC (see CMakeLists.txt).

  ==============================================================================
*/

#include "NativeMediaPlayer_Apple.h"
#import <AVFoundation/AVFoundation.h>
#import <CoreVideo/CoreVideo.h>
#import <QuartzCore/QuartzCore.h>
#include <vector>

#if ! __has_feature (objc_arc)
 #error "NativeMediaPlayer_Apple.mm must be compiled with -fobjc-arc"
#endif

static NSURL* makeFileURL(const juce::String& path)
{
    return [NSURL fileURLWithPath: [NSString stringWithUTF8String: path.toRawUTF8()]];
}

// ==============================================================================
// Audio track of a video container, decoded by AVAssetReader
// ==============================================================================
class AVAssetAudioStream : public MediaAudioStream
{
public:
    static std::unique_ptr<MediaAudioStream> create(const juce::String& path, double outputSampleRate)
    {
        std::unique_ptr<AVAssetAudioStream> s(new AVAssetAudioStream());

        if (s->open(path, outputSampleRate))
            return s;

        // A video without sound still needs a clock
        if (s->hasVideoTrack && s->lengthSeconds > 0.0)
            return std::make_unique<SilentStream>(outputSampleRate, s->lengthSeconds);

        return nullptr;
    }

    ~AVAssetAudioStream() override { closeReader(); }

    double getSampleRate() const override    { return sampleRate; }
    double getLengthSeconds() const override { return lengthSeconds; }

    bool seek(double seconds) override
    {
        @autoreleasepool { return startReader(seconds); }
    }

    int read(float* left, float* right, int numFrames) override
    {
        int done = 0;

        while (done < numFrames)
        {
            if (chunkPos >= chunkFrames && !loadNextChunk())
                break;

            const int n = juce::jmin(numFrames - done, chunkFrames - chunkPos);
            const float* src = chunk.data() + (size_t)chunkPos * 2;

            for (int i = 0; i < n; ++i)
            {
                left[done + i]  = src[i * 2];
                right[done + i] = src[i * 2 + 1];
            }

            chunkPos += n;
            done += n;
        }

        return done;
    }

private:
    AVAssetAudioStream() = default;

    bool open(const juce::String& path, double outputSampleRate)
    {
        @autoreleasepool
        {
            sampleRate = outputSampleRate;
            asset = [AVURLAsset URLAssetWithURL: makeFileURL(path)
                                        options: @{ AVURLAssetPreferPreciseDurationAndTimingKey: @YES }];
            if (asset == nil) return false;

            hasVideoTrack = [asset tracksWithMediaType: AVMediaTypeVideo].count > 0;
            const double seconds = CMTimeGetSeconds(asset.duration);
            lengthSeconds = std::isfinite(seconds) ? seconds : 0.0;

            track = [[asset tracksWithMediaType: AVMediaTypeAudio] firstObject];

            return track != nil && lengthSeconds > 0.0 && startReader(0.0);
        }
    }

    // An AVAssetReader cannot move, so seeking means starting a new one at the new time
    bool startReader(double seconds)
    {
        closeReader();

        NSError* error = nil;
        reader = [[AVAssetReader alloc] initWithAsset: asset error: &error];
        if (reader == nil || error != nil) { closeReader(); return false; }

        NSDictionary* settings = @{ AVFormatIDKey:               @(kAudioFormatLinearPCM),
                                    AVLinearPCMBitDepthKey:      @32,
                                    AVLinearPCMIsFloatKey:       @YES,
                                    AVLinearPCMIsBigEndianKey:   @NO,
                                    AVLinearPCMIsNonInterleaved: @NO,
                                    AVNumberOfChannelsKey:       @2,
                                    AVSampleRateKey:             @(sampleRate) };

        output = [[AVAssetReaderTrackOutput alloc] initWithTrack: track outputSettings: settings];
        output.alwaysCopiesSampleData = NO;

        if (![reader canAddOutput: output]) { closeReader(); return false; }
        [reader addOutput: output];

        reader.timeRange = CMTimeRangeMake(CMTimeMakeWithSeconds(seconds, 90000), kCMTimePositiveInfinity);

        if (![reader startReading]) { closeReader(); return false; }
        return true;
    }

    void closeReader()
    {
        if (reader != nil && reader.status == AVAssetReaderStatusReading)
            [reader cancelReading];

        output = nil;
        reader = nil;
        chunkPos = chunkFrames = 0;
    }

    bool loadNextChunk()
    {
        chunkPos = chunkFrames = 0;

        @autoreleasepool
        {
            while (reader != nil && reader.status == AVAssetReaderStatusReading)
            {
                CMSampleBufferRef sample = [output copyNextSampleBuffer];
                if (sample == nullptr) return false; // end of stream, or failed

                if (CMBlockBufferRef block = CMSampleBufferGetDataBuffer(sample))
                {
                    // Copied, because the block is not guaranteed to be contiguous
                    chunk.resize(CMBlockBufferGetDataLength(block) / sizeof(float));

                    if (!chunk.empty()
                        && CMBlockBufferCopyDataBytes(block, 0, chunk.size() * sizeof(float), chunk.data()) == kCMBlockBufferNoErr)
                        chunkFrames = (int)(chunk.size() / 2);
                }

                CFRelease(sample);

                if (chunkFrames > 0) return true;
            }
        }

        return false;
    }

    AVURLAsset* asset = nil;
    AVAssetTrack* track = nil;
    AVAssetReader* reader = nil;
    AVAssetReaderTrackOutput* output = nil;

    std::vector<float> chunk; // interleaved stereo
    int chunkPos = 0, chunkFrames = 0;
    double sampleRate = 44100.0, lengthSeconds = 0.0;
    bool hasVideoTrack = false;
};

// ==============================================================================
// Video: a muted AVPlayer kept in step with the audio clock (message thread only)
// ==============================================================================
class VideoFrameExtractor
{
public:
    explicit VideoFrameExtractor(const juce::String& path)
    {
        output = [[AVPlayerItemVideoOutput alloc] initWithPixelBufferAttributes:
                     @{ (id)kCVPixelBufferPixelFormatTypeKey: @(kCVPixelFormatType_32BGRA) }];

        AVURLAsset* asset = [AVURLAsset URLAssetWithURL: makeFileURL(path) options: nil];
        item = [AVPlayerItem playerItemWithAsset: asset];

        // Phones store how to turn the picture next to the pixels. A video output hands
        // out the pixels as stored, unless a composition turns them first.
        AVAssetTrack* track = [[asset tracksWithMediaType: AVMediaTypeVideo] firstObject];

        if (track != nil && ! CGAffineTransformIsIdentity(track.preferredTransform))
            item.videoComposition = [AVVideoComposition videoCompositionWithPropertiesOfAsset: asset];

        [item addOutput: output];

        player = [AVPlayer playerWithPlayerItem: item];
        player.muted = YES;
        player.actionAtItemEnd = AVPlayerActionAtItemEndPause;
        player.automaticallyWaitsToMinimizeStalling = NO;
    }

    ~VideoFrameExtractor()
    {
        [player pause];
        [item removeOutput: output];
        [player replaceCurrentItemWithPlayerItem: nil];
    }

    juce::Image getFrame(double audioSeconds, bool isPlaying, float rate)
    {
        if (item.status == AVPlayerItemStatusReadyToPlay)
            followAudio(audioSeconds, isPlaying, rate);

        const CMTime now = isPlaying ? [output itemTimeForHostTime: CACurrentMediaTime()]
                                     : [player currentTime];

        if (CMTIME_IS_VALID(now) && [output hasNewPixelBufferForItemTime: now])
        {
            if (CVPixelBufferRef buffer = [output copyPixelBufferForItemTime: now itemTimeForDisplay: nullptr])
            {
                lastFrame = toImage(buffer);
                CVPixelBufferRelease(buffer);
            }
        }

        return lastFrame;
    }

private:
    void followAudio(double audioSeconds, bool isPlaying, float rate)
    {
        const double drift = audioSeconds - CMTimeGetSeconds([player currentTime]);
        const double nowSeconds = CACurrentMediaTime();

        if (!isPlaying)
        {
            if (player.rate != 0.0f) [player pause];

            if (std::abs(drift) > 0.05 && nowSeconds - lastSeekTime > 0.25)
                seekTo(audioSeconds, nowSeconds);

            return;
        }

        if (std::abs(drift) > 0.4 && nowSeconds - lastSeekTime > 1.0)
            seekTo(audioSeconds, nowSeconds);

        // Small drift is absorbed by running the video slightly faster or slower
        const float correction = std::abs(drift) > 0.03 ? juce::jlimit(-0.08f, 0.08f, (float)drift * 0.5f) : 0.0f;
        const float wanted = rate * (1.0f + correction);

        if (std::abs(player.rate - wanted) > 0.005f)
            player.rate = wanted;
    }

    void seekTo(double seconds, double nowSeconds)
    {
        lastSeekTime = nowSeconds;
        [player seekToTime: CMTimeMakeWithSeconds(seconds, 90000)
           toleranceBefore: kCMTimeZero
            toleranceAfter: kCMTimeZero];
    }

    static juce::Image toImage(CVPixelBufferRef buffer)
    {
        CVPixelBufferLockBaseAddress(buffer, kCVPixelBufferLock_ReadOnly);

        const int width  = (int)CVPixelBufferGetWidth(buffer);
        const int height = (int)CVPixelBufferGetHeight(buffer);
        const auto* src  = static_cast<const juce::uint8*>(CVPixelBufferGetBaseAddress(buffer));
        const size_t srcStride = CVPixelBufferGetBytesPerRow(buffer);

        juce::Image image(juce::Image::ARGB, width, height, false, juce::SoftwareImageType());

        {
            juce::Image::BitmapData dest(image, juce::Image::BitmapData::writeOnly);

            for (int y = 0; y < height; ++y)
                memcpy(dest.getLinePointer(y), src + (size_t)y * srcStride, (size_t)width * 4);
        }

        CVPixelBufferUnlockBaseAddress(buffer, kCVPixelBufferLock_ReadOnly);
        return image;
    }

    AVPlayer* player = nil;
    AVPlayerItem* item = nil;
    AVPlayerItemVideoOutput* output = nil;
    juce::Image lastFrame;
    double lastSeekTime = 0.0;
};

// ==============================================================================
// NativeMediaPlayer_Apple
// ==============================================================================

NativeMediaPlayer_Apple::NativeMediaPlayer_Apple()
{
    formatManager.registerBasicFormats();
}

NativeMediaPlayer_Apple::~NativeMediaPlayer_Apple() = default;

bool NativeMediaPlayer_Apple::prepareToPlay(int samplesPerBlock, double sampleRate)
{
    currentSampleRate = sampleRate;
    audio.prepare(samplesPerBlock, sampleRate);
    return true;
}

void NativeMediaPlayer_Apple::releaseResources()
{
    unload();
}

void NativeMediaPlayer_Apple::unload()
{
    audio.setStream(nullptr);

    const juce::ScopedLock sl(videoRequestLock);
    requestedVideoPath.clear();
    videoRequestChanged = true;
}

bool NativeMediaPlayer_Apple::loadFile(const juce::String& path)
{
    unload();

    const juce::File file(path);
    if (!file.existsAsFile()) return false;

    const bool isVideoContainer = file.hasFileExtension("mp4;m4v;mov");

    @autoreleasepool
    {
        std::unique_ptr<MediaAudioStream> stream;

        if (!isVideoContainer)
        {
            std::unique_ptr<juce::AudioFormatReader> reader(formatManager.createReaderFor(file));

            if (reader != nullptr && reader->sampleRate > 0 && reader->lengthInSamples > 0)
                stream = std::make_unique<FormatReaderStream>(std::move(reader));
        }

        // Also the fallback for audio files that JUCE can't open
        if (stream == nullptr)
            stream = AVAssetAudioStream::create(path, currentSampleRate);

        if (stream == nullptr) return false;

        audio.setStream(std::move(stream));
    }

    if (isVideoContainer)
    {
        const juce::ScopedLock sl(videoRequestLock);
        requestedVideoPath = path;
        videoRequestChanged = true;
    }

    return true;
}

float NativeMediaPlayer_Apple::getPosition() const
{
    const double length = audio.getLengthSeconds();
    return length > 0.0 ? (float)juce::jlimit(0.0, 1.0, audio.getPositionSeconds() / length) : 0.0f;
}

void NativeMediaPlayer_Apple::setPosition(float pos)
{
    audio.seek((double)pos * audio.getLengthSeconds());
}

juce::Image NativeMediaPlayer_Apple::getCurrentVideoFrame()
{
    @autoreleasepool
    {
        juce::String newPath;
        bool changed = false;

        {
            const juce::ScopedLock sl(videoRequestLock);
            std::swap(changed, videoRequestChanged);
            newPath = requestedVideoPath;
        }

        if (changed)
        {
            video.reset();

            if (newPath.isNotEmpty())
                video = std::make_unique<VideoFrameExtractor>(newPath);
        }

        if (video == nullptr) return {};

        const double heard = juce::jmax(0.0, audio.getPositionSeconds()
                                                 - outputLatencySeconds.load() * (double)audio.getRate());

        return video->getFrame(heard, audio.isPlaying(), audio.getRate());
    }
}

// ==============================================================================
// macOS must not put the engine to sleep (App Nap) while its window is hidden
// ==============================================================================
void keepProcessResponsive()
{
   #if TARGET_OS_OSX
    static id<NSObject> activity = [[NSProcessInfo processInfo]
        beginActivityWithOptions: NSActivityUserInitiatedAllowingIdleSystemSleep | NSActivityLatencyCritical
                          reason: @"Real-time media playback"];
    (void) activity;
   #endif
}

// Opens the plugin's editor off screen and writes what it shows as a PNG: uisnapshot <out.png> [seconds-to-wait] [x,y tap]
// uisnapshot <out.png> <seconds> <tapx,tapy|-> [dragx,dragy,dy]: a drag (editor pixels) goes to whatever control is there, e.g. a panel knob.
// (x,y in the screen's own 800x480 coordinates; the tap goes through the editor's mouse handlers)
#include <cstdio>
#include <functional>
#include <typeinfo>
#include <cstdlib>

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_gui_basics/juce_gui_basics.h>

#include "ScEditor.h"
#include "ScProcessor.h"

namespace {
struct FixedTempo : juce::AudioPlayHead {  // SV_TEST_BPM=150: a host that reports this tempo
    double bpm = 120;
    juce::Optional<PositionInfo> getPosition() const override { PositionInfo p; p.setBpm(bpm); return p; }
};
}

int main(int argc, char** argv) {
    if (argc < 2) { std::fprintf(stderr, "usage: uisnapshot <out.png> [seconds] [x,y]\n"); return 2; }
    juce::ScopedJuceInitialiser_GUI juce;
    ScProcessor processor;
    processor.setPlayConfigDetails(0, 2, 48000, 512);
    FixedTempo tempo;
    if (const char* bpm = std::getenv("SV_TEST_BPM")) { tempo.bpm = std::atof(bpm); processor.setPlayHead(&tempo); }
    long blocks = 0;
    processor.prepareToPlay(48000, 512);
    std::unique_ptr<juce::AudioProcessorEditor> editor(processor.createEditor());
    editor->setVisible(true);
    const double seconds = argc > 2 ? std::atof(argv[2]) : 4.0;
    int tapX = -1, tapY = -1;
    if (argc > 3) std::sscanf(argv[3], "%d,%d", &tapX, &tapY);
    ScreenView* screen = nullptr;
    const std::function<void(juce::Component&)> find = [&](juce::Component& c) {  // the screen sits inside the editor's root component
        for (auto* child : c.getChildren()) { if (auto* s = dynamic_cast<ScreenView*>(child)) screen = s; find(*child); }
    };
    find(*editor);
    int dragX = -1, dragY = 0, dragDy = 0;
    if (argc > 4) std::sscanf(argv[4], "%d,%d,%d", &dragX, &dragY, &dragDy);
    juce::AudioBuffer<float> audio(2, 512);
    juce::MidiBuffer midi;
    const auto start = juce::Time::getMillisecondCounterHiRes();
    bool tapped = false, released = false;
    while ((juce::Time::getMillisecondCounterHiRes() - start) / 1000.0 < seconds) {
        juce::MessageManager::getInstance()->runDispatchLoopUntil(10);
        processor.processBlock(audio, midi);  // keeps the output ring drained, as a host would
        ++blocks;
        const double t = (juce::Time::getMillisecondCounterHiRes() - start) / 1000.0;
        // The tap goes through the editor's own mouse handlers, with JUCE mouse events made by hand.
        const auto event = [&](juce::Point<float> p, bool dragged) {
            return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(), p, juce::ModifierKeys(), 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, screen, screen,
                                    juce::Time::getCurrentTime(), p, juce::Time::getCurrentTime(), 1, dragged);
        };
        if (screen && tapX >= 0 && !tapped && t > seconds - 2.0) { screen->mouseDown(event({static_cast<float>(tapX), static_cast<float>(tapY)}, false)); tapped = true; }
        if (screen && tapped && !released && t > seconds - 1.5) { screen->mouseUp(event({static_cast<float>(tapX), static_cast<float>(tapY)}, true)); released = true; }
    }
    if (dragX >= 0) {
        float before = -1, after = -1;
        processor.engine().readParam(13, before);
        auto* target = editor->getComponentAt(dragX, dragY);
        if (dragDy == 12345) { std::printf("component at (%d,%d): %s\n", dragX, dragY, target ? typeid(*target).name() : "none"); target = nullptr; }  // only say what is there
        if (target && target != editor.get()) {
            const auto down = target->getLocalPoint(editor.get(), juce::Point<float>(static_cast<float>(dragX), static_cast<float>(dragY)));
            const auto mk = [&](juce::Point<float> p, bool dragged) {
                return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(), p, juce::ModifierKeys(), 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, target, target,
                                        juce::Time::getCurrentTime(), down, juce::Time::getCurrentTime(), 1, dragged);
            };
            target->mouseDown(mk(down, false));
            for (int i = 1; i <= 10; ++i) {
                target->mouseDrag(mk({down.x, down.y + dragDy * i / 10.0f}, true));
                for (int k = 0; k < 20; ++k) { juce::MessageManager::getInstance()->runDispatchLoopUntil(10); processor.processBlock(audio, midi); }
            }
            target->mouseUp(mk({down.x, down.y + dragDy}, true));
            for (int k = 0; k < 40; ++k) { juce::MessageManager::getInstance()->runDispatchLoopUntil(10); processor.processBlock(audio, midi); }
        }
        processor.engine().readParam(13, after);
        std::printf("drag of %d at (%d,%d): control %s, attack %.4f -> %.4f\n", dragDy, dragX, dragY, target ? typeid(*target).name() : "none", before, after);
    }
    if (std::getenv("SV_TEST_BPM")) std::printf("tap LED messages %u in %.1f s of audio: %.1f beats at %.0f BPM\n", processor.engine().panelLedCount(74), blocks * 512 / 48000.0, blocks * 512 / 48000.0 * tempo.bpm / 60, tempo.bpm);
    std::printf("status: %s\n", processor.statusText().toRawUTF8());
    const juce::Image image = editor->createComponentSnapshot(editor->getLocalBounds());
    juce::File file(argv[1]);
    file.deleteFile();
    if (auto stream = file.createOutputStream()) { juce::PNGImageFormat png; png.writeImageToStream(image, *stream); }
    std::printf("wrote %s (%d x %d)\n", argv[1], image.getWidth(), image.getHeight());
    editor.reset();
    return 0;
}

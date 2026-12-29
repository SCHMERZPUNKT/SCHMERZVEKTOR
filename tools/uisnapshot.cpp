// Opens the plugin's editor off screen and writes what it shows as a PNG: uisnapshot <out.png> [seconds-to-wait] [x,y tap]
// (x,y in the screen's own 800x480 coordinates; the tap goes through the editor's mouse handlers)
#include <cstdio>
#include <cstdlib>

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_gui_basics/juce_gui_basics.h>

#include "ScEditor.h"
#include "ScProcessor.h"

int main(int argc, char** argv) {
    if (argc < 2) { std::fprintf(stderr, "usage: uisnapshot <out.png> [seconds] [x,y]\n"); return 2; }
    juce::ScopedJuceInitialiser_GUI juce;
    ScProcessor processor;
    processor.setPlayConfigDetails(0, 2, 48000, 512);
    processor.prepareToPlay(48000, 512);
    std::unique_ptr<juce::AudioProcessorEditor> editor(processor.createEditor());
    editor->setVisible(true);
    const double seconds = argc > 2 ? std::atof(argv[2]) : 4.0;
    int tapX = -1, tapY = -1;
    if (argc > 3) std::sscanf(argv[3], "%d,%d", &tapX, &tapY);
    ScreenView* screen = nullptr;
    for (auto* child : editor->getChildren()) if (auto* s = dynamic_cast<ScreenView*>(child)) screen = s;
    juce::AudioBuffer<float> audio(2, 512);
    juce::MidiBuffer midi;
    const auto start = juce::Time::getMillisecondCounterHiRes();
    bool tapped = false, released = false;
    while ((juce::Time::getMillisecondCounterHiRes() - start) / 1000.0 < seconds) {
        juce::MessageManager::getInstance()->runDispatchLoopUntil(10);
        processor.processBlock(audio, midi);  // keeps the output ring drained, as a host would
        const double t = (juce::Time::getMillisecondCounterHiRes() - start) / 1000.0;
        // The tap goes through the editor's own mouse handlers, with JUCE mouse events made by hand.
        const auto event = [&](juce::Point<float> p, bool dragged) {
            return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(), p, juce::ModifierKeys(), 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, screen, screen,
                                    juce::Time::getCurrentTime(), p, juce::Time::getCurrentTime(), 1, dragged);
        };
        if (screen && tapX >= 0 && !tapped && t > seconds - 2.0) { screen->mouseDown(event({static_cast<float>(tapX), static_cast<float>(tapY)}, false)); tapped = true; }
        if (screen && tapped && !released && t > seconds - 1.5) { screen->mouseUp(event({static_cast<float>(tapX), static_cast<float>(tapY)}, true)); released = true; }
    }
    std::printf("status: %s\n", processor.statusText().toRawUTF8());
    const juce::Image image = editor->createComponentSnapshot(editor->getLocalBounds());
    juce::File file(argv[1]);
    file.deleteFile();
    if (auto stream = file.createOutputStream()) { juce::PNGImageFormat png; png.writeImageToStream(image, *stream); }
    std::printf("wrote %s (%d x %d)\n", argv[1], image.getWidth(), image.getHeight());
    editor.reset();
    return 0;
}

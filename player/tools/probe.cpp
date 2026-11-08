#include <alsa/asoundlib.h>
#include <dbus/dbus.h>
#include <wayland-client.h>

#include <cstdio>
#include <string>
#include <thread>

int main(int argc, char** argv)
{
    if (argc < 2)
        return 0;
    std::string name = argv[1];
    snd_pcm_t* pcm = nullptr;
    if (snd_pcm_open(&pcm, name.c_str(), SND_PCM_STREAM_PLAYBACK, SND_PCM_NONBLOCK) == 0)
        snd_pcm_close(pcm);
    wl_display* d = wl_display_connect(nullptr);
    if (d)
        wl_display_disconnect(d);
    std::thread t([] { dbus_threads_init_default(); });
    t.join();
    printf("%s\n", name.c_str());
    return 0;
}

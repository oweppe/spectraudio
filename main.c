#include <stdio.h>
#include <SDL/SDL.h>
#include "kiss_fftr.h"

#include <stdio.h>
#include <unistd.h>
#include <string.h>
#include <errno.h>
#include <math.h>

/* Use the newer ALSA API */
#define ALSA_PCM_NEW_HW_PARAMS_API
#include <alsa/asoundlib.h>

#define CONFIG_FILE "spectraudio.conf"
#define MAX_LINE 512

static char device[256] = "None";

typedef struct {
    int width;
    int height;
    int depth;
    int fake_fmin;
    int fake_fmax;
    int fsamp;
    int buf_size;
    int fft_size;
    int fft_shift;
    Uint8 init_gain;
    Uint8 init_offset;
    int autogain_window;
    int autogain_convergence;
} config_t;

static config_t cfg = {
    1080,
    1080,
    32,
    50,
    20000,
    22050,
    400000,
    4096,
    0,
    50,
    200,
    256,
    100
};

static void trim(char *s)
{
    char *e = s + strlen(s) - 1;
    while (e > s && (*e == ' ' || *e == '\t' || *e == '\r' || *e == '\n'))
        *e-- = '\0';
}

static void load_config(const char *path)
{
    FILE *f = fopen(path, "r");
    if (!f) return;

    char line[MAX_LINE];
    while (fgets(line, sizeof(line), f)) {
        trim(line);
        if (line[0] == '#' || line[0] == '\0') continue;

        char key[MAX_LINE], val[MAX_LINE];
        if (sscanf(line, "%511[^=]=%511s", key, val) != 2) continue;

        trim(key);
        trim(val);

        if      (strcmp(key, "width")      == 0) cfg.width      = atoi(val);
        else if (strcmp(key, "height")     == 0) cfg.height     = atoi(val);
        else if (strcmp(key, "depth")      == 0) cfg.depth      = atoi(val);
        else if (strcmp(key, "fake_fmin")  == 0) cfg.fake_fmin  = atoi(val);
        else if (strcmp(key, "fake_fmax")  == 0) cfg.fake_fmax  = atoi(val);
        else if (strcmp(key, "fsamp")      == 0) cfg.fsamp      = atoi(val);
        else if (strcmp(key, "buf_size")   == 0) cfg.buf_size   = atoi(val);
        else if (strcmp(key, "fft_size")   == 0) cfg.fft_size   = atoi(val);
        else if (strcmp(key, "fft_shift")  == 0) cfg.fft_shift  = atoi(val);
        else if (strcmp(key, "init_gain")  == 0) cfg.init_gain  = atoi(val);
        else if (strcmp(key, "init_offset")== 0) cfg.init_offset= atoi(val);
        else if (strcmp(key, "autogain_window") == 0) cfg.autogain_window = atoi(val);
        else if (strcmp(key, "autogain_convergence") == 0) cfg.autogain_convergence = atoi(val);
        else if (strcmp(key, "device")     == 0) {
            strncpy(device, val, sizeof(device) - 1);
            device[sizeof(device) - 1] = '\0';
        }
    }
    fclose(f);

    if (cfg.fft_shift <= 0 || cfg.fft_shift > cfg.fft_size) {
        cfg.fft_shift = cfg.fft_size / 8;
    }
}

typedef struct {
    Uint8 gain;
    Uint8 offset;
} fftcontext;

Uint8 logmag(kiss_fft_cpx value, fftcontext params)
{
    float x = (float)value.r;
    float y = (float)value.i;
    float d = x*x + y*y;
    float logd;
    if (d>0) logd = log(d/2.);
    else logd = -21;
    float res = logd*params.gain + params.offset;
    if (res > 255.) return 255;
    if (res > 0.) return (Uint8)res;
    return 0;
}

void hann(float *vectorin, float* hannwin, float* vectorout, int fft_size)
{
    for(int i=0;i < fft_size;i++) {
        vectorout[i]=vectorin[i]/2.*hannwin[i];
    }
}

Uint32 genaudio(float *buffer)
{
    Uint32 last_cnt = SDL_GetTicks();
    static Uint16 freq = 0;
    static Uint32 remaining = 0;

    if (freq == 0) {
        freq = cfg.fake_fmin;
        remaining = cfg.fsamp / cfg.fake_fmin;
    }

    Uint32 current_cnt = SDL_GetTicks();
    Uint32 duration_ms;
    if (current_cnt - last_cnt < (1<<31) ) {
        duration_ms = current_cnt - last_cnt;
    }
    else {
        duration_ms = (~0)  - (current_cnt - last_cnt) + 1;
    }
    last_cnt = current_cnt;
    Uint32 nsamples = duration_ms * cfg.fsamp/1000;

    for(Uint32 index = 0; index < nsamples; index++)
    {
        if (remaining < (cfg.fsamp / freq) / 2) {
            buffer[index]  = 0.9;
        }
        else {
            buffer[index]  = -0.9;
        }
        remaining--;
        if (remaining == 0) {
            freq++;
            if (freq == cfg.fake_fmax) {
                freq = cfg.fake_fmin;
            }
            remaining = cfg.fsamp / freq;
        }
    }
    return nsamples;
}

void setpixel(SDL_Surface *screen, int x, int y, Uint8 r, Uint8 g, Uint8 b)
{
    Uint32 *pixmem32;
    Uint32 colour;

    colour = SDL_MapRGB( screen->format, r, g, b );

    pixmem32 = (Uint32*) screen->pixels  + y*screen->w + x;
    *pixmem32 = colour;
}

void DrawScreen(SDL_Surface* screen, kiss_fft_cpx* column, Uint16* logmap, fftcontext *params)
{
    static int x = 0;
    int y;
    static float mag_window[1024];
    static int window_idx = 0;
    static int window_full = 0;
    static int fill_count = 0;
    static float mean = 0;
    static float stddev = 0;

    if(SDL_MUSTLOCK(screen)) {
        if(SDL_LockSurface(screen) < 0) return;
    }

    for(y = 0; y < screen->h; y++ ) {
        Uint8 mag = logmag(column[cfg.fft_size/2 - 1 - logmap[y]], *params);
        setpixel(screen, x, y, mag, 0, 0);

        mag_window[window_idx] = (float)mag;
        window_idx = (window_idx + 1) % cfg.autogain_window;
        if (fill_count < cfg.autogain_window) fill_count++;
        if (fill_count == cfg.autogain_window) window_full = 1;
    }

    if (window_full) {
        float sum = 0;
        for (int i = 0; i < cfg.autogain_window; i++) {
            sum += mag_window[i];
        }
        mean = sum / cfg.autogain_window;

        float sumsq = 0;
        for (int i = 0; i < cfg.autogain_window; i++) {
            float diff = mag_window[i] - mean;
            sumsq += diff * diff;
        }
        stddev = sqrtf(sumsq / cfg.autogain_window);

        float target_mean = 128.0f;
        float target_stddev = 64.0f;

        if (cfg.autogain_convergence > 0 && mean > 0.01f) {
            float factor = (float)cfg.autogain_convergence / 100.0f;
            float target_gain = params->gain * (target_mean / mean);
            int new_gain = (int)(params->gain + (target_gain - params->gain) * factor);
            if (new_gain < 1) new_gain = 1;
            if (new_gain > 255) new_gain = 255;
            params->gain = (Uint8)new_gain;

            int target_offset = (int)(target_mean - mean * params->gain);
            int current_offset = params->offset;
            int new_offset = (int)(current_offset + (target_offset - current_offset) * factor);
            if (new_offset < 0) new_offset = 0;
            if (new_offset > 255) new_offset = 255;
            params->offset = (Uint8)new_offset;
        }
    }

    if (x< screen->w - 1) {
        x++;
    }
    else {
        x = 0;
    }

    if(SDL_MUSTLOCK(screen)) SDL_UnlockSurface(screen);

    SDL_Flip(screen);
}


static void print_help(const char *progname, const char *device)
{
    printf("Usage: %s [config_file] [options]\n\n"
           "Options (override config file defaults):\n"
           "  --list-dev        List available capture devices\n"
           "  --width N         Window width (default: %d)\n"
           "  --height N        Window height (default: %d)\n"
           "  --depth N         Color depth (default: %d)\n"
           "  --fsamp N         Sample rate (default: %d)\n"
           "  --buf_size N      Buffer size in samples (default: %d)\n"
           "  --fft_size N      FFT size (default: %d)\n"
           "  --fft_shift N     FFT hop size (default: %d)\n"
           "  --fake_fmin N     Fake audio min frequency (default: %d)\n"
           "  --fake_fmax N     Fake audio max frequency (default: %d)\n"
           "  --init_gain N     Initial gain (default: %d)\n"
           "  --init_offset N   Initial offset (default: %d)\n"
          "  --autogain-window N          Sliding window size for autogain (default: %d)\n"
           "  --autogain-convergence N     Convergence factor 0-100 (default: %d)\n"
           "  --device TEXT     ALSA capture device (default: %s)\n"
           "  --help            Show this help message\n\n"
           "Keyboard Actions:\n"
           "  Up/Down   Increase/decrease gain\n"
           "  Left/Right  Increase/decrease frequency offset\n"
           "  Escape    Quit\n",
           progname,
           1080, 1080, 32,
           22050, 400000,
           4096, 0,
           50, 20000,
           50, 200, 256, 100,
           device);
}

static void list_devices(void)
{
    int card;
    int rc;

    printf("Available capture devices:\n\n");

    card = -1;
    while ((rc = snd_card_next(&card)) >= 0 && card >= 0) {
        char *name;
        char **hints;

        rc = snd_card_get_name(card, &name);
        if (rc < 0) name = "(unknown)";

        rc = snd_device_name_hint(card, "pcm", (void ***)&hints);
        if (rc >= 0 && hints) {
            char **h = hints;
            while (*h) {
                char *dname = snd_device_name_get_hint(*h, "NAME");
                char *desc = snd_device_name_get_hint(*h, "DESC");
                char *type = snd_device_name_get_hint(*h, "TYPE");

                if (dname && type && strcmp(type, "hw") == 0) {
                    printf("  %-40s", dname);
                    if (desc) printf(" (%s)", desc);
                    printf("\n");
                }
                free(dname);
                free(desc);
                h++;
            }
            snd_device_name_free_hint((void **)hints);
        }
    }

    printf("\nUse --device <name> to select a device.\n");
    printf("Use --device None to use the built-in fake audio generator.\n");
}

static void parse_args(const char *progname, int argc, char* argv[])
{
    int list_dev = 0;

    for (int i = 0; i < argc; i++) {
        if (strcmp(argv[i], "--list-dev") == 0) {
            list_dev = 1;
        } else if (strcmp(argv[i], "--width") == 0 && i + 1 < argc) {
            cfg.width = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--height") == 0 && i + 1 < argc) {
            cfg.height = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--depth") == 0 && i + 1 < argc) {
            cfg.depth = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--fake_fmin") == 0 && i + 1 < argc) {
            cfg.fake_fmin = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--fake_fmax") == 0 && i + 1 < argc) {
            cfg.fake_fmax = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--fsamp") == 0 && i + 1 < argc) {
            cfg.fsamp = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--buf_size") == 0 && i + 1 < argc) {
            cfg.buf_size = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--fft_size") == 0 && i + 1 < argc) {
            cfg.fft_size = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--fft_shift") == 0 && i + 1 < argc) {
            cfg.fft_shift = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--init_gain") == 0 && i + 1 < argc) {
            cfg.init_gain = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--init_offset") == 0 && i + 1 < argc) {
            cfg.init_offset = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--autogain-window") == 0 && i + 1 < argc) {
            cfg.autogain_window = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--autogain-convergence") == 0 && i + 1 < argc) {
            cfg.autogain_convergence = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--device") == 0 && i + 1 < argc) {
            strncpy(device, argv[++i], sizeof(device) - 1);
            device[sizeof(device) - 1] = '\0';
        } else if (strcmp(argv[i], "--help") == 0) {
            print_help(progname, device);
            exit(0);
        } else if (argv[i][0] == '-') {
            fprintf(stderr, "Error: unknown option '%s'\n\n", argv[i]);
            print_help(progname, device);
            exit(1);
        }
    }

    if (list_dev) {
        list_devices();
        exit(0);
    }

    if (cfg.fft_shift <= 0 || cfg.fft_shift > cfg.fft_size) {
        cfg.fft_shift = cfg.fft_size / 8;
    }
}

int main(int argc, char* argv[])
{
    const char *config_path = CONFIG_FILE;
    if (argc > 1) {
        config_path = argv[1];
    }
    load_config(config_path);

    /* Re-parse argv, skipping the config file argument */
    int arg_start = (argc > 1 && argv[1][0] != '-') ? 2 : 1;
    parse_args(argv[0], argc - arg_start, argv + arg_start);

    int use_fake = (strcmp(device, "None") == 0);
    int copy_trig = cfg.buf_size - cfg.fsamp;

    int quit = 0;
    // SDL Initialization
    SDL_Surface *screen;
    SDL_Event event;
    if (SDL_Init(SDL_INIT_VIDEO) < 0 ) return 1;
    if (!(screen = SDL_SetVideoMode(cfg.width, cfg.height, cfg.depth, SDL_HWSURFACE)))
    {
        SDL_Quit();
        return 1;
    }

    // ALSA initialization
    int dir = 0;
    char *alsabuffer = NULL;
    snd_pcm_t *handle = NULL;
    snd_pcm_hw_params_t *alsaparams = NULL;
    snd_pcm_uframes_t alsaframes = 0;
    int alsasize = 0;

    if (!use_fake) {
        int rc = snd_pcm_open(&handle, device, SND_PCM_STREAM_CAPTURE, 0);
       if (rc < 0) {
            fprintf(stderr, "unable to open pcm device '%s': %s\n", device, snd_strerror(rc));
            list_devices();
            exit(1);
        }
        snd_pcm_hw_params_alloca(&alsaparams);
        snd_pcm_hw_params_any(handle, alsaparams);
        snd_pcm_hw_params_set_access(handle, alsaparams, SND_PCM_ACCESS_RW_INTERLEAVED);
        snd_pcm_hw_params_set_format(handle, alsaparams, SND_PCM_FORMAT_S16_LE);
        snd_pcm_hw_params_set_channels(handle, alsaparams, 2);
        unsigned int val = cfg.fsamp;
        snd_pcm_hw_params_set_rate_near(handle, alsaparams, &val, &dir);
        alsaframes = cfg.fft_shift;
        snd_pcm_hw_params_set_period_size_near(handle, alsaparams, &alsaframes, &dir);
        rc = snd_pcm_hw_params(handle, alsaparams);
        if (rc < 0) {
            fprintf(stderr, "unable to set hw parameters: %s\n", snd_strerror(rc));
            list_devices();
            snd_pcm_close(handle);
            exit(1);
        }
        snd_pcm_hw_params_get_period_size(alsaparams, &alsaframes, &dir);
        alsasize = alsaframes * 4;
        alsabuffer = (char *) malloc(alsasize);
    }

    // FFT Initialization
    fftcontext params;
    params.gain = cfg.init_gain;
    params.offset = cfg.init_offset;
    float *samples_buf;
    float *han_buf;
    kiss_fft_cpx *fft_buf;
    float *hannwin;
    Uint32 wrcnt = 0;
    Uint32 rdcnt = 0;
    samples_buf = (float *)malloc(cfg.buf_size*sizeof(kiss_fft_scalar));
    han_buf = (float *)malloc(cfg.fft_size*sizeof(float));
    fft_buf = (kiss_fft_cpx *)malloc(cfg.fft_size*sizeof(kiss_fft_cpx));
    hannwin = (float *)malloc(cfg.fft_size*sizeof(float));
    kiss_fftr_cfg mycfg=kiss_fftr_alloc(cfg.fft_size,0,NULL,NULL);
    // preprocess hanning window
    for(int i=0;i < cfg.fft_size;i++) {
        hannwin[i]=1.-cos(2.*M_PI*i/(cfg.fft_size-1));
    }
    // preprocess vertical log mapping
    Uint16 *logmap;
    logmap = (Uint16 *)malloc(screen->h*sizeof(Uint16));
    const float clogfact = (cfg.fft_size/2 - 1)/log(screen->h);
    logmap[0] = 0;
    for(int i=1;i <screen->h;i++) {
        logmap[i] = (Uint16)(clogfact*log(i));
    }
    while(!quit) {
        if (use_fake) {
            Uint32 ns = genaudio(&samples_buf[wrcnt]);
            wrcnt += ns;
        } else {
            int rc = snd_pcm_readi(handle, alsabuffer, alsaframes);
            if (rc == -EPIPE) {
                fprintf(stderr, "overrun occurred\n");
                snd_pcm_prepare(handle);
            } else if (rc < 0) {
                fprintf(stderr, "error from read: %s\n", snd_strerror(rc));
            } else if (rc != (int)alsaframes) {
                fprintf(stderr, "short read, read %d alsaframes\n", rc);
            }
            // recopy to float
            for (int i=0;i<alsasize/2;i++) {
                Sint16* sampbuffer = (Sint16 *)alsabuffer;
                samples_buf[wrcnt + i] = sampbuffer[2*i]/65536. + sampbuffer[2*i+1]/65536.;
            }
             wrcnt += alsaframes;
        }
         // manage buffer
         if (wrcnt > copy_trig) {
             if(wrcnt - rdcnt > cfg.buf_size/2) {
                 printf("Abort, overflow\n");
                 return 0;
             }
             printf("recopy %d %d ", wrcnt, rdcnt);
             memcpy((Uint8 *)samples_buf, (Uint8 *)&samples_buf[rdcnt], sizeof(float)* (wrcnt - rdcnt));
             wrcnt = wrcnt - rdcnt;
             rdcnt = 0;
             printf("to %d %d \n", wrcnt, rdcnt);
         }
         if (wrcnt - rdcnt >= cfg.fft_size) {
            // perform FFT
            hann(&samples_buf[rdcnt], hannwin, han_buf, cfg.fft_size);
            kiss_fftr(mycfg, han_buf, fft_buf);
            DrawScreen(screen, fft_buf, logmap, &params);
            rdcnt += cfg.fft_shift;
         }

         while(SDL_PollEvent(&event)) {
              switch (event.type) {
                  case SDL_QUIT:
	                  quit = 1;
	                  break;
                  case SDL_KEYDOWN: {
                      const Uint8 *state = SDL_GetKeyState(NULL);
                      if (state[SDLK_DOWN]) params.gain -= 1;
                      if (state[SDLK_UP]) params.gain += 1;
                      if (state[SDLK_RIGHT]) params.offset += 1;
                      if (state[SDLK_LEFT]) params.offset -= 1;
                      if (state[SDLK_ESCAPE]) quit = 1;
                      printf("gain=%d, offset=%d\n",params.gain, params.offset);
                      break;
                  }
              }
         }
    }

    SDL_Quit();
  
    if (!use_fake) {
        snd_pcm_drain(handle);
        snd_pcm_close(handle);
    }
    free(logmap);
    free(hannwin);
    free(alsabuffer);
    free(samples_buf);
    free(han_buf);
    free(fft_buf);
    return 0;
}

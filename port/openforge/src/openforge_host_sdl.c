/*
 * OPENFORGE_HOST_SDL.C
 *
 * Platform-layer SDL3 helper for OpenForge (live audio audition playback).
 * Compiled with platform_cflags so SDL3/SDL.h is cleanly available without
 * mixing XDK headers and C89 game flags.
 */

#include <SDL3/SDL.h>
#include <stdint.h>
#include <stddef.h>
#include <string.h>

static SDL_AudioStream *s_forge_audition_stream = NULL;

void openforge_host_audio_stop(void)
{
	if (s_forge_audition_stream)
	{
		SDL_ClearAudioStream(s_forge_audition_stream);
		SDL_DestroyAudioStream(s_forge_audition_stream);
		s_forge_audition_stream = NULL;
	}
}

int openforge_host_audio_play(int16_t const *pcm, uint32_t frames, int channels, int rate)
{
	SDL_AudioSpec spec;
	if (!pcm || frames == 0 || channels <= 0 || rate <= 0)
		return 0;

	openforge_host_audio_stop();
	SDL_zero(spec);
	spec.format = SDL_AUDIO_S16;
	spec.channels = channels;
	spec.freq = rate;

	s_forge_audition_stream = SDL_OpenAudioDeviceStream(
		SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, NULL, NULL);
	if (!s_forge_audition_stream)
		return 0;
	SDL_PutAudioStreamData(
		s_forge_audition_stream,
		pcm,
		(int)(frames * (uint32_t)channels * (uint32_t)sizeof(int16_t)));
	SDL_ResumeAudioStreamDevice(s_forge_audition_stream);
	return 1;
}

int openforge_host_open_url(char const *url)
{
	if (!url || strncmp(url, "https://", 8) != 0)
		return 0;
	return SDL_OpenURL(url) ? 1 : 0;
}

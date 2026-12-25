/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * S10 port, round 151: whether a film is offered iOS's stereo.
 *
 * iOS makes a film's left and right of the iPhone's four microphones. The S10 has two, one at each end; the sound plug-in
 * gives each of them for the iPhone's two at that end (userspace/hakios-audio), which is what the iPhone's four hear of a
 * sound that comes from its side, so left and right are apart and front and back are not. Whether iOS's own sound chain takes
 * it nobody has seen yet, and a film without a sound is worse than one with one channel. So stereo is offered from the start
 * of cameracaptured after the first sound that worked, and taken back for good if it does not start.
 *
 * The boot argument cam_mic: 0 no microphone in films, 1 as above (the default), 2 stereo at once, 3 never stereo.
 */
#ifndef FILM_SOUND_H
#define FILM_SOUND_H

/* 0: not known yet; 'M' one channel has worked, 'S' stereo has, 'N' stereo was offered and the sound did not start */
static char
film_sound_letter(const char *path)
{
	char letter = 0;
	int fd = open(path, O_RDONLY);

	if (fd >= 0) {
		if (read(fd, &letter, 1) != 1 || (letter != 'M' && letter != 'S' && letter != 'N')) {
			letter = 0;
		}
		close(fd);
	}
	return letter;
}

static bool
film_sound_offered(uint64_t mode, char letter)
{
	return mode == 2 || (mode == 1 && (letter == 'M' || letter == 'S'));
}

/* What the file is to say after a start of the sound that went well or did not; 0: as it is. */
static char
film_sound_after(char letter, bool offered, bool started)
{
	if (!started) {
		return offered && letter != 'S' && letter != 'N' ? 'N' : 0;
	}
	return offered ? (letter != 'S' ? 'S' : 0) : letter == 0 ? 'M' : 0;
}

static void
film_sound_write(const char *path, char letter)
{
	int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);

	if (fd >= 0) {
		(void)!write(fd, &letter, 1);
		close(fd);
	}
}
#endif

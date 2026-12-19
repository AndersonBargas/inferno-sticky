#
# The music app's player (apps/music/play.b): decodes an MP3 with the
# Mp3 module and writes 16-bit stereo PCM to an Inferno audio file,
# /dev/audio of this machine or of another one mounted here (the emu on
# the computer, at /n/client/dev/audio, when the Sticky runs under cpu).
#
Play: module
{
	PATH:	con "/dis/lib/musicplay.dis";

	init:	fn(): string;

	# (path of the audio data file, what to call it)
	sinks:	fn(): list of (string, string);

	# start playing file to sink; ev gets
	#	"pos <seconds>"	once a second
	#	"mono"		decoding fell behind: switched to mono
	#	"done"		the end of the file
	#	"err <msg>"	playback stopped
	start:	fn(file: string, sink: string, mono: int, ev: chan of string): string;
	pause:	fn(on: int);
	setmono: fn(on: int);
	stop:	fn();
};

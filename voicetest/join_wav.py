"""Join 16-bit mono WAVs of the same rate end to end:  python join_wav.py <out.wav> <a.wav> <b.wav> ..."""
import array
import sys
import wave

data, fs = array.array('h'), None
for p in sys.argv[2:]:
    w = wave.open(p)
    fs = fs or w.getframerate()
    assert w.getframerate() == fs and w.getnchannels() == 1 and w.getsampwidth() == 2, p
    data.extend(array.array('h', w.readframes(w.getnframes())))
o = wave.open(sys.argv[1], 'wb')
o.setnchannels(1)
o.setsampwidth(2)
o.setframerate(fs)
o.writeframes(data.tobytes())
o.close()

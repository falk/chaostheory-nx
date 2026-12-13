"""Hash large profiling inputs without materializing another copy in memory."""
import hashlib


def file_sha256(path):
    digest = hashlib.sha256()
    buf = memoryview(bytearray(128 * 1024))
    with path.open('rb') as stream:
        while n := stream.readinto(buf):
            digest.update(buf[:n])
    return digest.hexdigest()

"""Bounded ClientHello parsing and destination isolation for the optional relay."""
import ssl
import unittest

from browser_tls_relay import allowed_host, client_hello_sni, http_request_host


class Reader:
    def __init__(self, data):
        self.data = data

    def recv(self, size):
        block = self.data[:min(size, 3)]
        self.data = self.data[len(block):]
        return block


def hello(host):
    incoming, outgoing = ssl.MemoryBIO(), ssl.MemoryBIO()
    client = ssl.create_default_context().wrap_bio(incoming, outgoing, server_hostname=host)
    try:
        client.do_handshake()
    except ssl.SSLWantReadError:
        pass
    return outgoing.read()


class BrowserTlsRelayTests(unittest.TestCase):
    def test_destination_allowlist(self):
        for host in ("baidu.com", "www.baidu.com", "one.two.bdstatic.com", "ppui-static-wap.cdn.bcebos.com"):
            self.assertTrue(allowed_host(host), host)
        for host in ("", "baidu.com.evil.test", "evilbaidu.com", "127.0.0.1", "www.baidu.com:80",
                     "www.baidu.com.", "www..baidu.com", "-www.baidu.com", "a" * 64 + ".baidu.com",
                     "www_baidu.com", "www.baidu.com\r\nInjected: yes"):
            self.assertFalse(allowed_host(host), host)

    def test_explicit_http_allowlist(self):
        request = b"GET /s?wd=test HTTP/1.1\r\nHost: www.baidu.com\r\n\r\n"
        self.assertEqual(http_request_host(Reader(request)), ("www.baidu.com", request))
        for request in (b"GET / HTTP/1.1\r\nHost: localhost\r\n\r\n",
                        b"GET / HTTP/1.1\r\nHost: www.baidu.com\r\nHost: baidu.com\r\n\r\n",
                        b"POST / HTTP/1.1\r\nHost: www.baidu.com\r\n\r\n", b"GET /"):
            with self.assertRaises(ValueError):
                http_request_host(Reader(request))

    def test_fragmented_hello_and_rejection(self):
        original = hello("www.baidu.com")
        host, wire = client_hello_sni(Reader(original))
        self.assertEqual(host, "www.baidu.com")
        self.assertEqual(wire, original)
        body = original[5:]
        fragmented = b"".join(b"\x16\x03\x01" + len(body[index:index + 64]).to_bytes(2, "big") +
                              body[index:index + 64] for index in range(0, len(body), 64))
        self.assertEqual(client_hello_sni(Reader(fragmented)), ("www.baidu.com", fragmented))
        for data in (original[:20], b"\x16\x03\x01\xff\xff", b"\x17\x03\x01\x00\x01x",
                     hello("www.example.com")):
            with self.assertRaises((ValueError, IndexError)):
                client_hello_sni(Reader(data))


if __name__ == "__main__":
    unittest.main()

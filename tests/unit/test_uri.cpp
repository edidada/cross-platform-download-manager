#include "common/uri.hpp"
#include "test_framework.hpp"

using namespace cpdm;

TEST(uri_parses_http_and_https) {
    auto plain = parse_url("http://example.com/path/file.bin?x=1");
    CHECK(plain.ok());
    CHECK_EQ(plain.value().scheme, std::string("http"));
    CHECK_EQ(plain.value().host, std::string("example.com"));
    CHECK_EQ(plain.value().port, uint16_t(80));
    CHECK_EQ(plain.value().target, std::string("/path/file.bin?x=1"));
    CHECK(!plain.value().secure);

    auto secure = parse_url("https://example.com:8443/a");
    CHECK(secure.ok());
    CHECK_EQ(secure.value().port, uint16_t(8443));
    CHECK(secure.value().secure);
}

TEST(uri_handles_ipv6_and_missing_path) {
    auto ipv6 = parse_url("http://[::1]:8080/file");
    CHECK(ipv6.ok());
    CHECK_EQ(ipv6.value().host, std::string("::1"));
    CHECK_EQ(ipv6.value().port, uint16_t(8080));

    auto root = parse_url("https://example.com");
    CHECK(root.ok());
    CHECK_EQ(root.value().target, std::string("/"));
}

TEST(uri_rejects_bad_input) {
    CHECK(!parse_url("example.com/file").ok());
    CHECK(!parse_url("http://").ok());
    CHECK(!parse_url("http://example.com/a\r\nX: y").ok());
    CHECK(!parse_url("http://example.com:99999/").ok());
    CHECK(!parse_url("file:///etc/passwd").ok());
    CHECK(!parse_url("gopher://example.com/file").ok());
}

TEST(uri_accepts_transfer_protocols) {
    auto ftp = parse_url("ftp://example.com/file.iso");
    CHECK(ftp.ok());
    CHECK_EQ(ftp.value().scheme, std::string("ftp"));
    CHECK_EQ(ftp.value().port, uint16_t(21));

    auto sftp = parse_url("sftp://example.com:2222/file.iso");
    CHECK(sftp.ok());
    CHECK_EQ(sftp.value().scheme, std::string("sftp"));
    CHECK_EQ(sftp.value().port, uint16_t(2222));

    auto ftps = parse_url("ftps://example.com/file");
    CHECK(ftps.ok());
    CHECK(ftps.value().secure);
    CHECK_EQ(ftps.value().port, uint16_t(990));
}

TEST(uri_filename_derivation) {
    CHECK_EQ(filename_from_url("https://example.com/dir/report%20final.zip"),
             std::string("report final.zip"));
    CHECK_EQ(filename_from_url("https://example.com/"), std::string("download.bin"));
    CHECK_EQ(filename_from_url("https://example.com/a/b/"), std::string("download.bin"));
    CHECK_EQ(sanitize_filename("../../etc/passwd"), std::string(".._.._etc_passwd"));
}

TEST(uri_percent_decoding) {
    CHECK_EQ(percent_decode("a%20b%2Fc"), std::string("a b/c"));
    CHECK_EQ(percent_decode("100%"), std::string("100%"));
    CHECK_EQ(percent_decode("%zz"), std::string("%zz"));
}

TEST(uri_loopback_detection) {
    CHECK(is_loopback_host("localhost"));
    CHECK(is_loopback_host("127.0.0.1"));
    CHECK(is_loopback_host("127.8.9.10"));
    CHECK(is_loopback_host("::1"));
    CHECK(!is_loopback_host("example.com"));
}

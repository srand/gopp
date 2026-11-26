// The testdata of Go 1.27.3's archive/tar and archive/zip, in
// tests/testdata/archive, embedded with #embed. The two bzip2-compressed tar
// files are gzip-compressed here, as go++ has no compress/bzip2.
// Generated: one array per file, and testdata() to look them up.
#pragma once

#include <gopp/base.hpp>
#include <gopp/slice.hpp>

#include <span>
#include <string_view>
#include <vector>

namespace go_archive_testdata {

namespace detail {

// Each array ends in an extra 0, so that empty files make arrays too.
inline constexpr unsigned char f_tar_file_and_dir_tar[] = {
#embed "testdata/archive/tar/file-and-dir.tar" suffix(,)
    0};
inline constexpr unsigned char f_tar_gnu_incremental_tar[] = {
#embed "testdata/archive/tar/gnu-incremental.tar" suffix(,)
    0};
inline constexpr unsigned char f_tar_gnu_long_nul_tar[] = {
#embed "testdata/archive/tar/gnu-long-nul.tar" suffix(,)
    0};
inline constexpr unsigned char f_tar_gnu_multi_hdrs_tar[] = {
#embed "testdata/archive/tar/gnu-multi-hdrs.tar" suffix(,)
    0};
inline constexpr unsigned char f_tar_gnu_nil_sparse_data_tar[] = {
#embed "testdata/archive/tar/gnu-nil-sparse-data.tar" suffix(,)
    0};
inline constexpr unsigned char f_tar_gnu_nil_sparse_hole_tar[] = {
#embed "testdata/archive/tar/gnu-nil-sparse-hole.tar" suffix(,)
    0};
inline constexpr unsigned char f_tar_gnu_not_utf8_tar[] = {
#embed "testdata/archive/tar/gnu-not-utf8.tar" suffix(,)
    0};
inline constexpr unsigned char f_tar_gnu_sparse_big_tar_base64[] = {
#embed "testdata/archive/tar/gnu-sparse-big.tar.base64" suffix(,)
    0};
inline constexpr unsigned char f_tar_gnu_sparse_many_zeros_tar_gz[] = {
#embed "testdata/archive/tar/gnu-sparse-many-zeros.tar.gz" suffix(,)
    0};
inline constexpr unsigned char f_tar_gnu_utf8_tar[] = {
#embed "testdata/archive/tar/gnu-utf8.tar" suffix(,)
    0};
inline constexpr unsigned char f_tar_gnu_tar[] = {
#embed "testdata/archive/tar/gnu.tar" suffix(,)
    0};
inline constexpr unsigned char f_tar_hardlink_tar[] = {
#embed "testdata/archive/tar/hardlink.tar" suffix(,)
    0};
inline constexpr unsigned char f_tar_hdr_only_tar[] = {
#embed "testdata/archive/tar/hdr-only.tar" suffix(,)
    0};
inline constexpr unsigned char f_tar_invalid_go17_tar[] = {
#embed "testdata/archive/tar/invalid-go17.tar" suffix(,)
    0};
inline constexpr unsigned char f_tar_issue10968_tar[] = {
#embed "testdata/archive/tar/issue10968.tar" suffix(,)
    0};
inline constexpr unsigned char f_tar_issue11169_tar[] = {
#embed "testdata/archive/tar/issue11169.tar" suffix(,)
    0};
inline constexpr unsigned char f_tar_issue12435_tar[] = {
#embed "testdata/archive/tar/issue12435.tar" suffix(,)
    0};
inline constexpr unsigned char f_tar_neg_size_tar_base64[] = {
#embed "testdata/archive/tar/neg-size.tar.base64" suffix(,)
    0};
inline constexpr unsigned char f_tar_nil_uid_tar[] = {
#embed "testdata/archive/tar/nil-uid.tar" suffix(,)
    0};
inline constexpr unsigned char f_tar_pax_bad_hdr_file_tar[] = {
#embed "testdata/archive/tar/pax-bad-hdr-file.tar" suffix(,)
    0};
inline constexpr unsigned char f_tar_pax_bad_hdr_large_tar_gz[] = {
#embed "testdata/archive/tar/pax-bad-hdr-large.tar.gz" suffix(,)
    0};
inline constexpr unsigned char f_tar_pax_bad_mtime_file_tar[] = {
#embed "testdata/archive/tar/pax-bad-mtime-file.tar" suffix(,)
    0};
inline constexpr unsigned char f_tar_pax_global_records_tar[] = {
#embed "testdata/archive/tar/pax-global-records.tar" suffix(,)
    0};
inline constexpr unsigned char f_tar_pax_multi_hdrs_tar[] = {
#embed "testdata/archive/tar/pax-multi-hdrs.tar" suffix(,)
    0};
inline constexpr unsigned char f_tar_pax_nil_sparse_data_tar[] = {
#embed "testdata/archive/tar/pax-nil-sparse-data.tar" suffix(,)
    0};
inline constexpr unsigned char f_tar_pax_nil_sparse_hole_tar[] = {
#embed "testdata/archive/tar/pax-nil-sparse-hole.tar" suffix(,)
    0};
inline constexpr unsigned char f_tar_pax_nul_path_tar[] = {
#embed "testdata/archive/tar/pax-nul-path.tar" suffix(,)
    0};
inline constexpr unsigned char f_tar_pax_nul_xattrs_tar[] = {
#embed "testdata/archive/tar/pax-nul-xattrs.tar" suffix(,)
    0};
inline constexpr unsigned char f_tar_pax_path_hdr_tar[] = {
#embed "testdata/archive/tar/pax-path-hdr.tar" suffix(,)
    0};
inline constexpr unsigned char f_tar_pax_pos_size_file_tar[] = {
#embed "testdata/archive/tar/pax-pos-size-file.tar" suffix(,)
    0};
inline constexpr unsigned char f_tar_pax_records_tar[] = {
#embed "testdata/archive/tar/pax-records.tar" suffix(,)
    0};
inline constexpr unsigned char f_tar_pax_sparse_big_tar_base64[] = {
#embed "testdata/archive/tar/pax-sparse-big.tar.base64" suffix(,)
    0};
inline constexpr unsigned char f_tar_pax_tar[] = {
#embed "testdata/archive/tar/pax.tar" suffix(,)
    0};
inline constexpr unsigned char f_tar_small_txt[] = {
#embed "testdata/archive/tar/small.txt" suffix(,)
    0};
inline constexpr unsigned char f_tar_small2_txt[] = {
#embed "testdata/archive/tar/small2.txt" suffix(,)
    0};
inline constexpr unsigned char f_tar_sparse_formats_tar[] = {
#embed "testdata/archive/tar/sparse-formats.tar" suffix(,)
    0};
inline constexpr unsigned char f_tar_star_tar[] = {
#embed "testdata/archive/tar/star.tar" suffix(,)
    0};
inline constexpr unsigned char f_tar_trailing_slash_tar[] = {
#embed "testdata/archive/tar/trailing-slash.tar" suffix(,)
    0};
inline constexpr unsigned char f_tar_ustar_file_devs_tar[] = {
#embed "testdata/archive/tar/ustar-file-devs.tar" suffix(,)
    0};
inline constexpr unsigned char f_tar_ustar_file_reg_tar[] = {
#embed "testdata/archive/tar/ustar-file-reg.tar" suffix(,)
    0};
inline constexpr unsigned char f_tar_ustar_tar[] = {
#embed "testdata/archive/tar/ustar.tar" suffix(,)
    0};
inline constexpr unsigned char f_tar_v7_tar[] = {
#embed "testdata/archive/tar/v7.tar" suffix(,)
    0};
inline constexpr unsigned char f_tar_writer_big_long_tar_base64[] = {
#embed "testdata/archive/tar/writer-big-long.tar.base64" suffix(,)
    0};
inline constexpr unsigned char f_tar_writer_big_tar[] = {
#embed "testdata/archive/tar/writer-big.tar" suffix(,)
    0};
inline constexpr unsigned char f_tar_writer_tar[] = {
#embed "testdata/archive/tar/writer.tar" suffix(,)
    0};
inline constexpr unsigned char f_tar_xattrs_tar[] = {
#embed "testdata/archive/tar/xattrs.tar" suffix(,)
    0};
inline constexpr unsigned char f_zip_comment_truncated_zip[] = {
#embed "testdata/archive/zip/comment-truncated.zip" suffix(,)
    0};
inline constexpr unsigned char f_zip_crc32_not_streamed_zip[] = {
#embed "testdata/archive/zip/crc32-not-streamed.zip" suffix(,)
    0};
inline constexpr unsigned char f_zip_dd_zip[] = {
#embed "testdata/archive/zip/dd.zip" suffix(,)
    0};
inline constexpr unsigned char f_zip_dupdir_zip[] = {
#embed "testdata/archive/zip/dupdir.zip" suffix(,)
    0};
inline constexpr unsigned char f_zip_go_no_datadesc_sig_zip_base64[] = {
#embed "testdata/archive/zip/go-no-datadesc-sig.zip.base64" suffix(,)
    0};
inline constexpr unsigned char f_zip_go_with_datadesc_sig_zip[] = {
#embed "testdata/archive/zip/go-with-datadesc-sig.zip" suffix(,)
    0};
inline constexpr unsigned char f_zip_gophercolor16x16_png[] = {
#embed "testdata/archive/zip/gophercolor16x16.png" suffix(,)
    0};
inline constexpr unsigned char f_zip_readme_notzip[] = {
#embed "testdata/archive/zip/readme.notzip" suffix(,)
    0};
inline constexpr unsigned char f_zip_readme_zip[] = {
#embed "testdata/archive/zip/readme.zip" suffix(,)
    0};
inline constexpr unsigned char f_zip_subdir_zip[] = {
#embed "testdata/archive/zip/subdir.zip" suffix(,)
    0};
inline constexpr unsigned char f_zip_symlink_zip[] = {
#embed "testdata/archive/zip/symlink.zip" suffix(,)
    0};
inline constexpr unsigned char f_zip_test_badbase_zip[] = {
#embed "testdata/archive/zip/test-badbase.zip" suffix(,)
    0};
inline constexpr unsigned char f_zip_test_baddirsz_zip[] = {
#embed "testdata/archive/zip/test-baddirsz.zip" suffix(,)
    0};
inline constexpr unsigned char f_zip_test_prefix_zip[] = {
#embed "testdata/archive/zip/test-prefix.zip" suffix(,)
    0};
inline constexpr unsigned char f_zip_test_trailing_junk_zip[] = {
#embed "testdata/archive/zip/test-trailing-junk.zip" suffix(,)
    0};
inline constexpr unsigned char f_zip_test_zip[] = {
#embed "testdata/archive/zip/test.zip" suffix(,)
    0};
inline constexpr unsigned char f_zip_time_22738_zip[] = {
#embed "testdata/archive/zip/time-22738.zip" suffix(,)
    0};
inline constexpr unsigned char f_zip_time_7zip_zip[] = {
#embed "testdata/archive/zip/time-7zip.zip" suffix(,)
    0};
inline constexpr unsigned char f_zip_time_go_zip[] = {
#embed "testdata/archive/zip/time-go.zip" suffix(,)
    0};
inline constexpr unsigned char f_zip_time_infozip_zip[] = {
#embed "testdata/archive/zip/time-infozip.zip" suffix(,)
    0};
inline constexpr unsigned char f_zip_time_osx_zip[] = {
#embed "testdata/archive/zip/time-osx.zip" suffix(,)
    0};
inline constexpr unsigned char f_zip_time_win7_zip[] = {
#embed "testdata/archive/zip/time-win7.zip" suffix(,)
    0};
inline constexpr unsigned char f_zip_time_winrar_zip[] = {
#embed "testdata/archive/zip/time-winrar.zip" suffix(,)
    0};
inline constexpr unsigned char f_zip_time_winzip_zip[] = {
#embed "testdata/archive/zip/time-winzip.zip" suffix(,)
    0};
inline constexpr unsigned char f_zip_unix_zip[] = {
#embed "testdata/archive/zip/unix.zip" suffix(,)
    0};
inline constexpr unsigned char f_zip_utf8_7zip_zip[] = {
#embed "testdata/archive/zip/utf8-7zip.zip" suffix(,)
    0};
inline constexpr unsigned char f_zip_utf8_infozip_zip[] = {
#embed "testdata/archive/zip/utf8-infozip.zip" suffix(,)
    0};
inline constexpr unsigned char f_zip_utf8_osx_zip[] = {
#embed "testdata/archive/zip/utf8-osx.zip" suffix(,)
    0};
inline constexpr unsigned char f_zip_utf8_winrar_zip[] = {
#embed "testdata/archive/zip/utf8-winrar.zip" suffix(,)
    0};
inline constexpr unsigned char f_zip_utf8_winzip_zip[] = {
#embed "testdata/archive/zip/utf8-winzip.zip" suffix(,)
    0};
inline constexpr unsigned char f_zip_winxp_zip[] = {
#embed "testdata/archive/zip/winxp.zip" suffix(,)
    0};
inline constexpr unsigned char f_zip_zip64_2_zip[] = {
#embed "testdata/archive/zip/zip64-2.zip" suffix(,)
    0};
inline constexpr unsigned char f_zip_zip64_zip[] = {
#embed "testdata/archive/zip/zip64.zip" suffix(,)
    0};
inline constexpr unsigned char f_zip_zip64_go126_deflate_zeros_5g_zsparse[] = {
#embed "testdata/archive/zip/zip64/go126-deflate-zeros-5g.zsparse" suffix(,)
    0};
inline constexpr unsigned char f_zip_zip64_go126_offset_eq_4g_zsparse[] = {
#embed "testdata/archive/zip/zip64/go126-offset-eq-4g.zsparse" suffix(,)
    0};
inline constexpr unsigned char f_zip_zip64_go126_offset_past_4g_zsparse[] = {
#embed "testdata/archive/zip/zip64/go126-offset-past-4g.zsparse" suffix(,)
    0};
inline constexpr unsigned char f_zip_zip64_go126_store_4g_minus_1_zsparse[] = {
#embed "testdata/archive/zip/zip64/go126-store-4g-minus-1.zsparse" suffix(,)
    0};
inline constexpr unsigned char f_zip_zip64_go126_store_4g_minus_2_zsparse[] = {
#embed "testdata/archive/zip/zip64/go126-store-4g-minus-2.zsparse" suffix(,)
    0};
inline constexpr unsigned char f_zip_zip64_go126_store_5g_zsparse[] = {
#embed "testdata/archive/zip/zip64/go126-store-5g.zsparse" suffix(,)
    0};
inline constexpr unsigned char f_zip_zip64_go126_store_exact_4g_zsparse[] = {
#embed "testdata/archive/zip/zip64/go126-store-exact-4g.zsparse" suffix(,)
    0};
inline constexpr unsigned char f_zip_zip64_go126_store_just_under_4g_zsparse[] = {
#embed "testdata/archive/zip/zip64/go126-store-just-under-4g.zsparse" suffix(,)
    0};
inline constexpr unsigned char f_zip_zip64_infozip_deflate_zeros_5g_zsparse[] = {
#embed "testdata/archive/zip/zip64/infozip-deflate-zeros-5g.zsparse" suffix(,)
    0};
inline constexpr unsigned char f_zip_zip64_infozip_offset_eq_4g_zsparse[] = {
#embed "testdata/archive/zip/zip64/infozip-offset-eq-4g.zsparse" suffix(,)
    0};
inline constexpr unsigned char f_zip_zip64_infozip_offset_past_4g_zsparse[] = {
#embed "testdata/archive/zip/zip64/infozip-offset-past-4g.zsparse" suffix(,)
    0};
inline constexpr unsigned char f_zip_zip64_infozip_store_4g_minus_1_zsparse[] = {
#embed "testdata/archive/zip/zip64/infozip-store-4g-minus-1.zsparse" suffix(,)
    0};
inline constexpr unsigned char f_zip_zip64_infozip_store_4g_minus_2_zsparse[] = {
#embed "testdata/archive/zip/zip64/infozip-store-4g-minus-2.zsparse" suffix(,)
    0};
inline constexpr unsigned char f_zip_zip64_infozip_store_5g_zsparse[] = {
#embed "testdata/archive/zip/zip64/infozip-store-5g.zsparse" suffix(,)
    0};
inline constexpr unsigned char f_zip_zip64_infozip_store_exact_4g_zsparse[] = {
#embed "testdata/archive/zip/zip64/infozip-store-exact-4g.zsparse" suffix(,)
    0};
inline constexpr unsigned char f_zip_zip64_infozip_store_just_under_4g_zsparse[] = {
#embed "testdata/archive/zip/zip64/infozip-store-just-under-4g.zsparse" suffix(,)
    0};
inline constexpr unsigned char f_zip_zip64_libarchive_deflate_zeros_5g_zsparse[] = {
#embed "testdata/archive/zip/zip64/libarchive-deflate-zeros-5g.zsparse" suffix(,)
    0};
inline constexpr unsigned char f_zip_zip64_libarchive_offset_eq_4g_zsparse[] = {
#embed "testdata/archive/zip/zip64/libarchive-offset-eq-4g.zsparse" suffix(,)
    0};
inline constexpr unsigned char f_zip_zip64_libarchive_offset_past_4g_zsparse[] = {
#embed "testdata/archive/zip/zip64/libarchive-offset-past-4g.zsparse" suffix(,)
    0};
inline constexpr unsigned char f_zip_zip64_libarchive_store_4g_minus_1_zsparse[] = {
#embed "testdata/archive/zip/zip64/libarchive-store-4g-minus-1.zsparse" suffix(,)
    0};
inline constexpr unsigned char f_zip_zip64_libarchive_store_4g_minus_2_zsparse[] = {
#embed "testdata/archive/zip/zip64/libarchive-store-4g-minus-2.zsparse" suffix(,)
    0};
inline constexpr unsigned char f_zip_zip64_libarchive_store_5g_zsparse[] = {
#embed "testdata/archive/zip/zip64/libarchive-store-5g.zsparse" suffix(,)
    0};
inline constexpr unsigned char f_zip_zip64_libarchive_store_exact_4g_zsparse[] = {
#embed "testdata/archive/zip/zip64/libarchive-store-exact-4g.zsparse" suffix(,)
    0};
inline constexpr unsigned char f_zip_zip64_libarchive_store_just_under_4g_zsparse[] = {
#embed "testdata/archive/zip/zip64/libarchive-store-just-under-4g.zsparse" suffix(,)
    0};

struct file {
    std::string_view name;
    std::span<const unsigned char> data;
};

inline constexpr file files[] = {
    {"tar/file-and-dir.tar", {f_tar_file_and_dir_tar, sizeof f_tar_file_and_dir_tar - 1}},
    {"tar/gnu-incremental.tar", {f_tar_gnu_incremental_tar, sizeof f_tar_gnu_incremental_tar - 1}},
    {"tar/gnu-long-nul.tar", {f_tar_gnu_long_nul_tar, sizeof f_tar_gnu_long_nul_tar - 1}},
    {"tar/gnu-multi-hdrs.tar", {f_tar_gnu_multi_hdrs_tar, sizeof f_tar_gnu_multi_hdrs_tar - 1}},
    {"tar/gnu-nil-sparse-data.tar", {f_tar_gnu_nil_sparse_data_tar, sizeof f_tar_gnu_nil_sparse_data_tar - 1}},
    {"tar/gnu-nil-sparse-hole.tar", {f_tar_gnu_nil_sparse_hole_tar, sizeof f_tar_gnu_nil_sparse_hole_tar - 1}},
    {"tar/gnu-not-utf8.tar", {f_tar_gnu_not_utf8_tar, sizeof f_tar_gnu_not_utf8_tar - 1}},
    {"tar/gnu-sparse-big.tar.base64", {f_tar_gnu_sparse_big_tar_base64, sizeof f_tar_gnu_sparse_big_tar_base64 - 1}},
    {"tar/gnu-sparse-many-zeros.tar.gz", {f_tar_gnu_sparse_many_zeros_tar_gz, sizeof f_tar_gnu_sparse_many_zeros_tar_gz - 1}},
    {"tar/gnu-utf8.tar", {f_tar_gnu_utf8_tar, sizeof f_tar_gnu_utf8_tar - 1}},
    {"tar/gnu.tar", {f_tar_gnu_tar, sizeof f_tar_gnu_tar - 1}},
    {"tar/hardlink.tar", {f_tar_hardlink_tar, sizeof f_tar_hardlink_tar - 1}},
    {"tar/hdr-only.tar", {f_tar_hdr_only_tar, sizeof f_tar_hdr_only_tar - 1}},
    {"tar/invalid-go17.tar", {f_tar_invalid_go17_tar, sizeof f_tar_invalid_go17_tar - 1}},
    {"tar/issue10968.tar", {f_tar_issue10968_tar, sizeof f_tar_issue10968_tar - 1}},
    {"tar/issue11169.tar", {f_tar_issue11169_tar, sizeof f_tar_issue11169_tar - 1}},
    {"tar/issue12435.tar", {f_tar_issue12435_tar, sizeof f_tar_issue12435_tar - 1}},
    {"tar/neg-size.tar.base64", {f_tar_neg_size_tar_base64, sizeof f_tar_neg_size_tar_base64 - 1}},
    {"tar/nil-uid.tar", {f_tar_nil_uid_tar, sizeof f_tar_nil_uid_tar - 1}},
    {"tar/pax-bad-hdr-file.tar", {f_tar_pax_bad_hdr_file_tar, sizeof f_tar_pax_bad_hdr_file_tar - 1}},
    {"tar/pax-bad-hdr-large.tar.gz", {f_tar_pax_bad_hdr_large_tar_gz, sizeof f_tar_pax_bad_hdr_large_tar_gz - 1}},
    {"tar/pax-bad-mtime-file.tar", {f_tar_pax_bad_mtime_file_tar, sizeof f_tar_pax_bad_mtime_file_tar - 1}},
    {"tar/pax-global-records.tar", {f_tar_pax_global_records_tar, sizeof f_tar_pax_global_records_tar - 1}},
    {"tar/pax-multi-hdrs.tar", {f_tar_pax_multi_hdrs_tar, sizeof f_tar_pax_multi_hdrs_tar - 1}},
    {"tar/pax-nil-sparse-data.tar", {f_tar_pax_nil_sparse_data_tar, sizeof f_tar_pax_nil_sparse_data_tar - 1}},
    {"tar/pax-nil-sparse-hole.tar", {f_tar_pax_nil_sparse_hole_tar, sizeof f_tar_pax_nil_sparse_hole_tar - 1}},
    {"tar/pax-nul-path.tar", {f_tar_pax_nul_path_tar, sizeof f_tar_pax_nul_path_tar - 1}},
    {"tar/pax-nul-xattrs.tar", {f_tar_pax_nul_xattrs_tar, sizeof f_tar_pax_nul_xattrs_tar - 1}},
    {"tar/pax-path-hdr.tar", {f_tar_pax_path_hdr_tar, sizeof f_tar_pax_path_hdr_tar - 1}},
    {"tar/pax-pos-size-file.tar", {f_tar_pax_pos_size_file_tar, sizeof f_tar_pax_pos_size_file_tar - 1}},
    {"tar/pax-records.tar", {f_tar_pax_records_tar, sizeof f_tar_pax_records_tar - 1}},
    {"tar/pax-sparse-big.tar.base64", {f_tar_pax_sparse_big_tar_base64, sizeof f_tar_pax_sparse_big_tar_base64 - 1}},
    {"tar/pax.tar", {f_tar_pax_tar, sizeof f_tar_pax_tar - 1}},
    {"tar/small.txt", {f_tar_small_txt, sizeof f_tar_small_txt - 1}},
    {"tar/small2.txt", {f_tar_small2_txt, sizeof f_tar_small2_txt - 1}},
    {"tar/sparse-formats.tar", {f_tar_sparse_formats_tar, sizeof f_tar_sparse_formats_tar - 1}},
    {"tar/star.tar", {f_tar_star_tar, sizeof f_tar_star_tar - 1}},
    {"tar/trailing-slash.tar", {f_tar_trailing_slash_tar, sizeof f_tar_trailing_slash_tar - 1}},
    {"tar/ustar-file-devs.tar", {f_tar_ustar_file_devs_tar, sizeof f_tar_ustar_file_devs_tar - 1}},
    {"tar/ustar-file-reg.tar", {f_tar_ustar_file_reg_tar, sizeof f_tar_ustar_file_reg_tar - 1}},
    {"tar/ustar.tar", {f_tar_ustar_tar, sizeof f_tar_ustar_tar - 1}},
    {"tar/v7.tar", {f_tar_v7_tar, sizeof f_tar_v7_tar - 1}},
    {"tar/writer-big-long.tar.base64", {f_tar_writer_big_long_tar_base64, sizeof f_tar_writer_big_long_tar_base64 - 1}},
    {"tar/writer-big.tar", {f_tar_writer_big_tar, sizeof f_tar_writer_big_tar - 1}},
    {"tar/writer.tar", {f_tar_writer_tar, sizeof f_tar_writer_tar - 1}},
    {"tar/xattrs.tar", {f_tar_xattrs_tar, sizeof f_tar_xattrs_tar - 1}},
    {"zip/comment-truncated.zip", {f_zip_comment_truncated_zip, sizeof f_zip_comment_truncated_zip - 1}},
    {"zip/crc32-not-streamed.zip", {f_zip_crc32_not_streamed_zip, sizeof f_zip_crc32_not_streamed_zip - 1}},
    {"zip/dd.zip", {f_zip_dd_zip, sizeof f_zip_dd_zip - 1}},
    {"zip/dupdir.zip", {f_zip_dupdir_zip, sizeof f_zip_dupdir_zip - 1}},
    {"zip/go-no-datadesc-sig.zip.base64", {f_zip_go_no_datadesc_sig_zip_base64, sizeof f_zip_go_no_datadesc_sig_zip_base64 - 1}},
    {"zip/go-with-datadesc-sig.zip", {f_zip_go_with_datadesc_sig_zip, sizeof f_zip_go_with_datadesc_sig_zip - 1}},
    {"zip/gophercolor16x16.png", {f_zip_gophercolor16x16_png, sizeof f_zip_gophercolor16x16_png - 1}},
    {"zip/readme.notzip", {f_zip_readme_notzip, sizeof f_zip_readme_notzip - 1}},
    {"zip/readme.zip", {f_zip_readme_zip, sizeof f_zip_readme_zip - 1}},
    {"zip/subdir.zip", {f_zip_subdir_zip, sizeof f_zip_subdir_zip - 1}},
    {"zip/symlink.zip", {f_zip_symlink_zip, sizeof f_zip_symlink_zip - 1}},
    {"zip/test-badbase.zip", {f_zip_test_badbase_zip, sizeof f_zip_test_badbase_zip - 1}},
    {"zip/test-baddirsz.zip", {f_zip_test_baddirsz_zip, sizeof f_zip_test_baddirsz_zip - 1}},
    {"zip/test-prefix.zip", {f_zip_test_prefix_zip, sizeof f_zip_test_prefix_zip - 1}},
    {"zip/test-trailing-junk.zip", {f_zip_test_trailing_junk_zip, sizeof f_zip_test_trailing_junk_zip - 1}},
    {"zip/test.zip", {f_zip_test_zip, sizeof f_zip_test_zip - 1}},
    {"zip/time-22738.zip", {f_zip_time_22738_zip, sizeof f_zip_time_22738_zip - 1}},
    {"zip/time-7zip.zip", {f_zip_time_7zip_zip, sizeof f_zip_time_7zip_zip - 1}},
    {"zip/time-go.zip", {f_zip_time_go_zip, sizeof f_zip_time_go_zip - 1}},
    {"zip/time-infozip.zip", {f_zip_time_infozip_zip, sizeof f_zip_time_infozip_zip - 1}},
    {"zip/time-osx.zip", {f_zip_time_osx_zip, sizeof f_zip_time_osx_zip - 1}},
    {"zip/time-win7.zip", {f_zip_time_win7_zip, sizeof f_zip_time_win7_zip - 1}},
    {"zip/time-winrar.zip", {f_zip_time_winrar_zip, sizeof f_zip_time_winrar_zip - 1}},
    {"zip/time-winzip.zip", {f_zip_time_winzip_zip, sizeof f_zip_time_winzip_zip - 1}},
    {"zip/unix.zip", {f_zip_unix_zip, sizeof f_zip_unix_zip - 1}},
    {"zip/utf8-7zip.zip", {f_zip_utf8_7zip_zip, sizeof f_zip_utf8_7zip_zip - 1}},
    {"zip/utf8-infozip.zip", {f_zip_utf8_infozip_zip, sizeof f_zip_utf8_infozip_zip - 1}},
    {"zip/utf8-osx.zip", {f_zip_utf8_osx_zip, sizeof f_zip_utf8_osx_zip - 1}},
    {"zip/utf8-winrar.zip", {f_zip_utf8_winrar_zip, sizeof f_zip_utf8_winrar_zip - 1}},
    {"zip/utf8-winzip.zip", {f_zip_utf8_winzip_zip, sizeof f_zip_utf8_winzip_zip - 1}},
    {"zip/winxp.zip", {f_zip_winxp_zip, sizeof f_zip_winxp_zip - 1}},
    {"zip/zip64-2.zip", {f_zip_zip64_2_zip, sizeof f_zip_zip64_2_zip - 1}},
    {"zip/zip64.zip", {f_zip_zip64_zip, sizeof f_zip_zip64_zip - 1}},
    {"zip/zip64/go126-deflate-zeros-5g.zsparse", {f_zip_zip64_go126_deflate_zeros_5g_zsparse, sizeof f_zip_zip64_go126_deflate_zeros_5g_zsparse - 1}},
    {"zip/zip64/go126-offset-eq-4g.zsparse", {f_zip_zip64_go126_offset_eq_4g_zsparse, sizeof f_zip_zip64_go126_offset_eq_4g_zsparse - 1}},
    {"zip/zip64/go126-offset-past-4g.zsparse", {f_zip_zip64_go126_offset_past_4g_zsparse, sizeof f_zip_zip64_go126_offset_past_4g_zsparse - 1}},
    {"zip/zip64/go126-store-4g-minus-1.zsparse", {f_zip_zip64_go126_store_4g_minus_1_zsparse, sizeof f_zip_zip64_go126_store_4g_minus_1_zsparse - 1}},
    {"zip/zip64/go126-store-4g-minus-2.zsparse", {f_zip_zip64_go126_store_4g_minus_2_zsparse, sizeof f_zip_zip64_go126_store_4g_minus_2_zsparse - 1}},
    {"zip/zip64/go126-store-5g.zsparse", {f_zip_zip64_go126_store_5g_zsparse, sizeof f_zip_zip64_go126_store_5g_zsparse - 1}},
    {"zip/zip64/go126-store-exact-4g.zsparse", {f_zip_zip64_go126_store_exact_4g_zsparse, sizeof f_zip_zip64_go126_store_exact_4g_zsparse - 1}},
    {"zip/zip64/go126-store-just-under-4g.zsparse", {f_zip_zip64_go126_store_just_under_4g_zsparse, sizeof f_zip_zip64_go126_store_just_under_4g_zsparse - 1}},
    {"zip/zip64/infozip-deflate-zeros-5g.zsparse", {f_zip_zip64_infozip_deflate_zeros_5g_zsparse, sizeof f_zip_zip64_infozip_deflate_zeros_5g_zsparse - 1}},
    {"zip/zip64/infozip-offset-eq-4g.zsparse", {f_zip_zip64_infozip_offset_eq_4g_zsparse, sizeof f_zip_zip64_infozip_offset_eq_4g_zsparse - 1}},
    {"zip/zip64/infozip-offset-past-4g.zsparse", {f_zip_zip64_infozip_offset_past_4g_zsparse, sizeof f_zip_zip64_infozip_offset_past_4g_zsparse - 1}},
    {"zip/zip64/infozip-store-4g-minus-1.zsparse", {f_zip_zip64_infozip_store_4g_minus_1_zsparse, sizeof f_zip_zip64_infozip_store_4g_minus_1_zsparse - 1}},
    {"zip/zip64/infozip-store-4g-minus-2.zsparse", {f_zip_zip64_infozip_store_4g_minus_2_zsparse, sizeof f_zip_zip64_infozip_store_4g_minus_2_zsparse - 1}},
    {"zip/zip64/infozip-store-5g.zsparse", {f_zip_zip64_infozip_store_5g_zsparse, sizeof f_zip_zip64_infozip_store_5g_zsparse - 1}},
    {"zip/zip64/infozip-store-exact-4g.zsparse", {f_zip_zip64_infozip_store_exact_4g_zsparse, sizeof f_zip_zip64_infozip_store_exact_4g_zsparse - 1}},
    {"zip/zip64/infozip-store-just-under-4g.zsparse", {f_zip_zip64_infozip_store_just_under_4g_zsparse, sizeof f_zip_zip64_infozip_store_just_under_4g_zsparse - 1}},
    {"zip/zip64/libarchive-deflate-zeros-5g.zsparse", {f_zip_zip64_libarchive_deflate_zeros_5g_zsparse, sizeof f_zip_zip64_libarchive_deflate_zeros_5g_zsparse - 1}},
    {"zip/zip64/libarchive-offset-eq-4g.zsparse", {f_zip_zip64_libarchive_offset_eq_4g_zsparse, sizeof f_zip_zip64_libarchive_offset_eq_4g_zsparse - 1}},
    {"zip/zip64/libarchive-offset-past-4g.zsparse", {f_zip_zip64_libarchive_offset_past_4g_zsparse, sizeof f_zip_zip64_libarchive_offset_past_4g_zsparse - 1}},
    {"zip/zip64/libarchive-store-4g-minus-1.zsparse", {f_zip_zip64_libarchive_store_4g_minus_1_zsparse, sizeof f_zip_zip64_libarchive_store_4g_minus_1_zsparse - 1}},
    {"zip/zip64/libarchive-store-4g-minus-2.zsparse", {f_zip_zip64_libarchive_store_4g_minus_2_zsparse, sizeof f_zip_zip64_libarchive_store_4g_minus_2_zsparse - 1}},
    {"zip/zip64/libarchive-store-5g.zsparse", {f_zip_zip64_libarchive_store_5g_zsparse, sizeof f_zip_zip64_libarchive_store_5g_zsparse - 1}},
    {"zip/zip64/libarchive-store-exact-4g.zsparse", {f_zip_zip64_libarchive_store_exact_4g_zsparse, sizeof f_zip_zip64_libarchive_store_exact_4g_zsparse - 1}},
    {"zip/zip64/libarchive-store-just-under-4g.zsparse", {f_zip_zip64_libarchive_store_just_under_4g_zsparse, sizeof f_zip_zip64_libarchive_store_just_under_4g_zsparse - 1}},
};

}  // namespace detail

// The contents of the file at name under tests/testdata/archive
// ("tar/gnu.tar"), in a slice of its own. Panics if there's no such file.
inline gopp::slice<gopp::byte> testdata(std::string_view name) {
    for (auto& f : detail::files) {
        if (f.name == name) return gopp::slice<gopp::byte>::of(std::span<const gopp::byte>(f.data.data(), f.data.size()));
    }
    gopp::panic("no testdata file");
}

// The names of the files under dir ("zip"), recursively, sorted.
inline std::vector<std::string_view> testdataFiles(std::string_view dir) {
    std::vector<std::string_view> names;
    for (auto& f : detail::files) {
        if (f.name.starts_with(dir) && f.name.size() > dir.size() && f.name[dir.size()] == '/') names.push_back(f.name);
    }
    return names;
}

}  // namespace go_archive_testdata

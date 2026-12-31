#!/usr/bin/perl
# SPDX-License-Identifier: BSD-2-Clause-Patent
use strict;
use warnings;

# PianoFingerprintWire.h validTaImage, plus file-backed PT_LOAD payload.
sub image {
    my ($file, $size) = @_;
    return unless $size >= 64 && $size <= 64 * 1024 * 1024;
    read($file, my $header, 64) == 64 or return;
    my ($magic, $type, $machine, $version, $offset, $eh, $ph, $count) =
        unpack('a7 @16 v v V @32 Q< @52 v v v', $header);
    return unless $magic eq "\x7fELF\x02\x01\x01" && $type == 3 && $machine == 183 &&
        $version == 1 && $eh == 64 && $ph == 56 && $count && $offset >= 64;
    my $end = $offset + $count * $ph;
    return if $end > $size;
    seek($file, $offset, 0) or return;
    my $payload = 0;
    for (1 .. $count) {
        read($file, my $entry, $ph) == $ph or return;
        my ($kind, $start, $bytes, $memory) = unpack('V @8 Q< @32 Q< Q<', $entry);
        next unless $kind == 1 && $bytes;
        return if $bytes > $memory || $start > $size || $bytes > $size - $start;
        $payload = 1 if $start + $bytes > $end;
    }
    return $payload;
}

my $report = @ARGV == 2 && $ARGV[0] eq '--report';
shift if $report;
@ARGV == 1 or die "Usage: validate-assets.pl ASSETS_DIR\n";
my $root = shift;
$root =~ s{/+\z}{} if $report;
my @paths;
my $failed = 0;

sub validate {
    my ($path, $length, $i) = @_;
    my $error = "Invalid or missing asset: $path\n";
    my $full = $root;
    for my $part (split '/', $path) {
        $full .= "/$part";
        die $error if -l $full;
    }
    -f $full or die $error;
    my $size = -s $full;
    $size && (!$length || $length == $size) or die $error;
    open my $file, '<:raw', $full or die $error;
    if (!$length) {
        image($file, $size) or die $error if $path eq 'firmware/gfpia.mdt';
        return;
    }
    read($file, my $data, $length) == $length or die $error;
    return unless defined $i;
    $error = "Invalid initialization buffer: $path\n";
    unpack('V', substr($data, 0x44, 4)) == $i or die $error;
    if ($i == 0) {
        substr($data, 0x278, 1) eq "\x04" or die $error;
    } elsif ($i >= 2 && $i <= 7) {
        substr($data, 0x7d008) eq pack('V3', ($i - 2) % 3, 0x124ff4, 1111) or die $error;
    } elsif ($i == 9) {
        my $db = pack('V', 0) . "/data/vendor_de/0/fpdata\0";
        substr($data, 0x6c, length($db)) eq $db or die $error;
    }
}

sub check {
    my ($path) = @_;
    if (!$report) {
        validate(@_);
        push @paths, $path;
        return;
    }
    # Only emit manifest paths, never input bytes or system diagnostics.
    my $ok = !-l $root && eval { validate(@_); 1 };
    $failed = 1 unless $ok;
    print($ok ? "OK " : "INVALID ", "$path\n");
}

check('firmware/gfpia.mdt');
# piano_gfpia.c initialization[] and init_payload().
my @names = ('1000', '1001', (map { "1113-asp-$_" } 0..2),
             (map { "1113-palm-$_" } 0..2), '1005', '1014');
my @sizes = (640, 360, (512020) x 6, 116, 624);
for my $i (0..$#names) {
    check("init/payload-$names[$i].bin", $sizes[$i], $i);
}
for (qw(gf_calibration gf_fdt_base gf_module_info_0 gf_otp_info)) {
    check("data/vendor_de/0/fpdata/$_.so");
}
check('persist/data/fingerprint_version', 4);
exit $failed if $report;
print "$_\n" for @paths;

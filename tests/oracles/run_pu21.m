% SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
% SPDX-License-Identifier: LGPL-2.1-or-later
%
% Octave oracle of the pu21_psnr and pu21_ssim metrics (chapter 9 §9.4.10, WI-4.301 acceptance test 1).
%
%   octave --no-gui -q tests/oracles/run_pu21.m <pu21_checkout> pattern <out.json>
%   octave --no-gui -q tests/oracles/run_pu21.m <pu21_checkout> files <dump_dir> <out.json>
%
% <pu21_checkout> is a clone of https://github.com/gfxdisp/pu21 at 78340c0c4c20908c6bdcf0931dfde763c53a24ad
% (BSD-3-Clause, (c) 2021 Graphics and Displays group, University of Cambridge; not vendored, #1313). The script
% calls its pu21_encoder (banding_glare) and computes what its matlab/pu21_metric.m computes:
%   'PSNRY': psnr(T, R, 256) on the PU21 encoding of the luminance,
%   'SSIM':  ssim(T, R, 'DynamicRange', 256) on the same planes,
% and the PSNR of each PU21-encoded R, G, B channel. pu21_metric.m forms the luminance with BT.709 weights; OVT uses
% the weights of the delivered primaries (§9.4.10), so this script forms Y itself and calls pu21.encode() directly.
% Octave's image package has no ssim(), so ssim_matlab() below implements MATLAB's documented ssim(): an 11 x 11
% Gaussian window with sigma 1.5, replicate padding, an output of the input size, C1 = (0.01 L)^2, C2 = (0.03 L)^2,
% exponents 1 (C3 = C2 / 2), and the mean of the map. Arithmetic is double.
%
% pattern: the 96 x 64 linear-light (cd/m², BT.2020) pair that core/tests/metrics/test_metrics_hdr.cpp builds with the
%   same formulas (float32 samples):
%     ref(x, y, c)  = 10^(-1 + 4 x / 95) * (1 + 0.3 sin(0.7 y + c))
%     dist(x, y, c) = ref(x, y, c) * (1 + 0.05 cos(0.9 x + 0.4 y + c))     x, y from 0, c = 0, 1, 2 for R, G, B
% files: <dump_dir>/meta.json {"width", "height", "frames", "primaries"} and ref_<k>.f32 / dist_<k>.f32, each three
%   float32 planes R, G, B (little-endian, row-major) of frame k, as the hidden "pu21 dump" test case writes them.
% The output JSON holds, per frame, y / r / g / b PSNR and the y SSIM, with full double precision (Octave jsonencode).

1;

function v = enc(pu21, l)
  v = pu21.encode(min(max(l, pu21.L_min), pu21.L_max));
end

function q = psnr256(t, r)
  mse = mean((t(:) - r(:)) .^ 2);
  q = 10 * log10(256 ^ 2 / mse);
end

function q = ssim_matlab(a, b, l)
  g = fspecial('gaussian', 11, 1.5);
  f = @(x) imfilter(x, g, 'replicate', 'same', 'conv');
  c1 = (0.01 * l) ^ 2;
  c2 = (0.03 * l) ^ 2;
  mux = f(a);
  muy = f(b);
  sx = f(a .* a) - mux .^ 2;
  sy = f(b .* b) - muy .^ 2;
  sxy = f(a .* b) - mux .* muy;
  m = ((2 * mux .* muy + c1) .* (2 * sxy + c2)) ./ ((mux .^ 2 + muy .^ 2 + c1) .* (sx + sy + c2));
  q = mean(m(:));
end

function s = score(pu21, ref, dist, wts)
  % ref, dist: H x W x 3 single linear light.
  lum = @(img) single(wts(1) * double(img(:, :, 1)) + wts(2) * double(img(:, :, 2)) + wts(3) * double(img(:, :, 3)));
  yr = enc(pu21, double(lum(ref)));
  yd = enc(pu21, double(lum(dist)));
  s = struct('y', psnr256(yd, yr), 'r', 0, 'g', 0, 'b', 0, 'ssim_y', ssim_matlab(yr, yd, 256));
  names = {'r', 'g', 'b'};
  for c = 1:3
    s.(names{c}) = psnr256(enc(pu21, double(dist(:, :, c))), enc(pu21, double(ref(:, :, c))));
  end
end

function img = read_planes(path, w, h)
  fid = fopen(path, 'r', 'ieee-le');
  v = fread(fid, w * h * 3, 'single=>single');
  fclose(fid);
  img = permute(reshape(v, w, h, 3), [2 1 3]);
end

args = argv();
addpath(fullfile(args{1}, 'matlab'));
pkg load image;
pu21 = pu21_encoder();
bt2020 = [0.2627, 0.6780, 0.0593];
bt709 = [0.2126, 0.7152, 0.0722];
frames = {};
if strcmp(args{2}, 'pattern')
  w = 96;
  h = 64;
  [x, y] = meshgrid(0:w - 1, 0:h - 1);
  ref = zeros(h, w, 3, 'single');
  dist = zeros(h, w, 3, 'single');
  for c = 0:2
    r = 10 .^ (-1 + 4 * x / (w - 1)) .* (1 + 0.3 * sin(0.7 * y + c));
    ref(:, :, c + 1) = single(r);
    dist(:, :, c + 1) = single(double(single(r)) .* (1 + 0.05 * cos(0.9 * x + 0.4 * y + c)));
  end
  frames{1} = score(pu21, ref, dist, bt2020);
  out = args{3};
  meta = struct('width', w, 'height', h, 'frames', 1, 'primaries', 9);
else
  meta = jsondecode(fileread(fullfile(args{3}, 'meta.json')));
  wts = bt2020;
  if meta.primaries == 1
    wts = bt709;
  end
  for k = 0:meta.frames - 1
    ref = read_planes(fullfile(args{3}, sprintf('ref_%d.f32', k)), meta.width, meta.height);
    dist = read_planes(fullfile(args{3}, sprintf('dist_%d.f32', k)), meta.width, meta.height);
    frames{k + 1} = score(pu21, ref, dist, wts);
  end
  out = args{4};
end
doc = struct('oracle', 'gfxdisp/pu21 78340c0c4c20908c6bdcf0931dfde763c53a24ad', 'octave', OCTAVE_VERSION, ...
             'width', meta.width, 'height', meta.height, 'primaries', meta.primaries);
doc.frames = frames;
fid = fopen(out, 'w');
fputs(fid, jsonencode(doc));
fputs(fid, "\n");
fclose(fid);

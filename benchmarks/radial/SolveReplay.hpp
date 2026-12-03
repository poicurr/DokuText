// Included by the diagnostic patch in ColrV1Renderer.cpp's unnamed namespace.
struct RadialQuery {
  Vec2 point;
  std::optional<float> parameter;
  std::array<uint8_t, 4> rgba{};
};

struct RadialReplayCounts {
  unsigned inputs{}, valid{}, invalid{}, validityDiff{}, parameterDiff{}, rgbaDiff{};
  double maxParameterDiff{};

  void compare(const RadialQuery &input, std::optional<float> actual,
               const std::vector<GradientStop> &stops, FT_PaintExtend extend) {
    ++inputs;
    input.parameter ? ++valid : ++invalid;
    if (actual.has_value() != input.parameter.has_value()) {
      ++validityDiff;
      return;
    }
    if (!actual)
      return;
    if (std::bit_cast<uint32_t>(*actual) != std::bit_cast<uint32_t>(*input.parameter)) {
      ++parameterDiff;
      maxParameterDiff = std::max(maxParameterDiff,
          std::abs(static_cast<double>(*actual) - *input.parameter));
    }
    if (sampleColorLine<true>(*actual, stops, extend) != input.rgba)
      ++rgbaDiff;
  }

  void print() const {
    std::cout << "[" << inputs << "," << valid << "," << invalid << ","
              << validityDiff << "," << parameterDiff << "," << rgbaDiff << ","
              << maxParameterDiff << "]";
  }
};

bool concentric(Vec2 c0, Vec2 c1, float r0, float r1) {
  return c0.x == c1.x && c0.y == c1.y && r0 == 0 && r1 > 0;
}

template <bool preserve>
auto concentricSolver(Vec2 c0, float r1) {
  // The public paint passes finite floats derived from FreeType fixed-point
  // values. In particular, a zero start radius converts to positive zero.
  const double radius = r1;
  const double a = -radius * radius;
  return [=](Vec2 point) -> std::optional<float> {
    const Vec2 q = subtract(point, c0);
    const double c = static_cast<double>(q.x) * q.x + static_cast<double>(q.y) * q.y;
    if (c == 0)
      return std::nullopt;
    if constexpr (preserve) {
      // b is -0. The stable quadratic formula returns its positive second
      // root c/root. Preserve the discriminant, square root and division.
      const double root = 0.5 * std::sqrt(0.0 - 4.0 * a * c);
      return static_cast<float>(c / root);
    }
    return static_cast<float>(std::sqrt(c) / radius);
  };
}

void replayRadial(const std::vector<RadialQuery> &points, Vec2 c0, Vec2 c1,
                  float r0, float r1, const std::vector<GradientStop> &stops,
                  FT_PaintExtend extend, const AffineTransform &inverse,
                  unsigned px, std::string_view mode) {
  const bool eligible = concentric(c0, c1, r0, r1);
  const auto solveGeneral = [=](Vec2 p) { return solveRadialParameter(p, c0, c1, r0, r1); };
  const auto fastStable = concentricSolver<true>(c0, r1);
  const auto fastDirect = concentricSolver<false>(c0, r1);
  const auto stable = [&](Vec2 p) { return eligible ? fastStable(p) : solveGeneral(p); };
  const auto direct = [&](Vec2 p) { return eligible ? fastDirect(p) : solveGeneral(p); };
  RadialReplayCounts actualStable, actualDirect, boundaryStable, boundaryDirect;
  for (const auto &p : points) {
    actualStable.compare(p, stable(p.point), stops, extend);
    actualDirect.compare(p, direct(p.point), stops, extend);
  }
  if (eligible) {
    // Zero-centered cases place the local samples on exact float neighbors.
    const Vec2 origin{};
    const auto stableBoundary = concentricSolver<true>(origin, r1);
    const auto directBoundary = concentricSolver<false>(origin, r1);
    const auto check = [&](Vec2 p, Vec2 center, const auto &a, const auto &b) {
      RadialQuery q{p, solveRadialParameter(p, center, center, 0, r1)};
      if (q.parameter)
        q.rgba = sampleColorLine<true>(*q.parameter, stops, extend);
      boundaryStable.compare(q, a(p), stops, extend);
      boundaryDirect.compare(q, b(p), stops, extend);
    };
    check(c0, c0, stable, direct);
    for (Vec2 p : {Vec2{std::nextafter(c0.x, -INFINITY),c0.y},
                   Vec2{std::nextafter(c0.x, INFINITY),c0.y},
                   Vec2{c0.x,std::nextafter(c0.y, -INFINITY)},
                   Vec2{c0.x,std::nextafter(c0.y, INFINITY)}})
      check(p, c0, stable, direct);
    std::vector<float> radii{0, r1, 2 * r1};
    for (const auto &stop : stops)
      radii.push_back(stop.offset * r1);
    for (float radius : radii) {
      for (float x : {std::nextafter(radius, -INFINITY), radius,
                      std::nextafter(radius, INFINITY)}) {
        for (Vec2 p : {Vec2{x, 0}, Vec2{0, -x}, Vec2{0.6F * x, 0.8F * x}})
          check(p, origin, stableBoundary, directBoundary);
      }
    }
  }
  std::cout << "{\"radial_check\":" << px << ",\"eligible\":" << (eligible ? 1 : 0)
            << ",\"extend\":" << static_cast<int>(extend)
            << ",\"center\":[" << c0.x << "," << c0.y << "," << c1.x << "," << c1.y
            << "],\"radii\":[" << r0 << "," << r1
            << "],\"stops\":" << stops.size() << ",\"alpha_stops\":"
            << std::count_if(stops.begin(), stops.end(), [](const auto &s) { return s.color[3] < 255; })
            << ",\"inverse\":[" << inverse.xx << "," << inverse.xy << "," << inverse.yx
            << "," << inverse.yy << "," << inverse.dx << "," << inverse.dy
            << "],\"actual_stable\":";
  actualStable.print();
  std::cout << ",\"actual_direct\":";
  actualDirect.print();
  std::cout << ",\"boundary_stable\":";
  boundaryStable.print();
  std::cout << ",\"boundary_direct\":";
  boundaryDirect.print();
  std::cout << "}\n";

  if (const char *path = std::getenv("DOKU_RADIAL_CAPTURE")) {
    std::ofstream capture(path, std::ios::binary | std::ios::app);
    capture.exceptions(std::ios::failbit | std::ios::badbit);
    const auto write = [&]<class T>(const T &value) {
      capture.write(reinterpret_cast<const char *>(&value), sizeof(T));
    };
    for (const auto &q : points) {
      write(q.point.x);
      write(q.point.y);
      write(static_cast<uint8_t>(q.parameter.has_value()));
      write(q.parameter.value_or(0));
      for (uint8_t channel : q.rgba)
        write(channel);
    }
    capture.close();
  }

  if (mode == "check" || !eligible)
    return;
  const bool useDirect = mode == "direct-AB" || mode == "direct-BA";
  const auto &real = useDirect ? actualDirect : actualStable;
  const auto &edge = useDirect ? boundaryDirect : boundaryStable;
  if (real.validityDiff || real.parameterDiff || real.rgbaDiff ||
      edge.validityDiff || edge.parameterDiff || edge.rgbaDiff)
    throw std::runtime_error("Radial candidate did not pass numeric comparison");

  std::vector<std::optional<float>> output(points.size());
  using Clock = std::chrono::steady_clock;
  // Both paths write to the same preallocated output in the captured order.
  // Validate every round outside the timed region. Selection and coefficient
  // preparation occur inside it for the specialized path.
  const auto write = [&](auto solve) {
    for (std::size_t i = 0; i < points.size(); ++i)
      output[i] = solve(points[i].point);
  };
  const auto run = [&](auto replay) {
    const auto start = Clock::now();
    replay();
    const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(
        Clock::now() - start).count();
    for (std::size_t i = 0; i < points.size(); ++i) {
      const auto expected = points[i].parameter;
      if (output[i] != expected || (expected &&
          std::bit_cast<uint32_t>(*output[i]) != std::bit_cast<uint32_t>(*expected)))
        throw std::runtime_error("Radial replay result mismatch");
    }
    return elapsed;
  };
  const auto general = [&] { write(solveGeneral); };
  const auto special = [&] {
    if (!concentric(c0, c1, r0, r1))
      write(solveGeneral);
    else if (useDirect)
      write(concentricSolver<false>(c0, r1));
    else
      write(concentricSolver<true>(c0, r1));
  };
  for (int i = -3; i < 41; ++i) {
    long long a, b;
    if (mode.ends_with("AB")) {
      a = run(general);
      b = run(special);
    } else {
      b = run(special);
      a = run(general);
    }
    if (i >= 0)
      std::cout << "{\"radial_replay\":" << px << ",\"order\":\"" << mode
                << "\",\"iteration\":" << i << ",\"ns\":[" << a << "," << b << "]}\n";
  }
}

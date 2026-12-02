/* Monomial minimal resolutions: Lyubeznik cancellation and support-lattice
 * homology. All implementation lives in this translation unit.
 * Differential entries are field coefficients plus implicit monomial labels;
 * finished black boxes use immutable compressed sparse columns.
 */
#include "kernel/mod2.h"
#include "coeffs/coeffs.h"
#include "misc/options.h"
#include <cstddef>
#include <map>
#include <vector>
#include <stdexcept>
namespace monres {
using Degree = std::vector<long>;
class Scalar {
  struct Adopt {};
  Scalar(number n, coeffs cf, Adopt): value(n), field(cf) {}
public:
  number value;
  coeffs field;
  Scalar(long n, coeffs cf): value(n_Init(n, cf)), field(cf) {}
  Scalar(const Scalar& n): value(n_Copy(n.value, n.field)), field(n.field) {}
  Scalar(Scalar&& n) noexcept: value(n.value), field(n.field) { n.field=NULL; }
  Scalar& operator=(const Scalar& n) {
    if(this!=&n) { number v=n_Copy(n.value,n.field); if(field) n_Delete(&value,field); value=v; field=n.field; } return *this;
  }
  Scalar& operator=(Scalar&& n) noexcept {
    if(this!=&n) { if(field) n_Delete(&value,field); value=n.value; field=n.field; n.field=NULL; } return *this;
  }
  ~Scalar() { if(field) n_Delete(&value,field); }
  bool isZero() const { return n_IsZero(value,field); }
  Scalar operator+(const Scalar& n) const { return Scalar(n_Add(value,n.value,field),field,Adopt()); }
  Scalar operator-(const Scalar& n) const { return Scalar(n_Sub(value,n.value,field),field,Adopt()); }
  Scalar operator*(const Scalar& n) const { return Scalar(n_Mult(value,n.value,field),field,Adopt()); }
  Scalar operator/(const Scalar& n) const {
    if(n.isZero()) throw std::runtime_error("zero pivot in monomial resolution");
    return Scalar(n_Div(value,n.value,field),field,Adopt());
  }
};
using Column=std::map<int,Scalar>;
struct Cell { Degree degree; Column boundary; };
using Complex=std::vector<std::vector<Cell>>;
}

// Sparse multigraded Lyubeznik resolution and homogeneous unit cancellation.
//
// A face i_1 < ... < i_p is retained exactly when no j < i_h divides
// lcm(m_i_h,...,m_i_p), for every h.  This is the L-admissibility criterion
// of G. Lyubeznik, J. Pure Appl. Algebra 51 (1988), 193--195.  Extending
// admissible suffixes by a new smallest vertex tests only the new suffix;
// a rejected suffix cannot occur in any admissible extension.  Admissible
// faces form a simplicial subcomplex, and their signed Taylor differential
// is a free resolution of the quotient by the input monomial ideal.
//
// Entries are stored as coefficients alone: the monomial of an entry is
// determined by the difference between its column and row multidegrees.
// Thus an entry is a unit precisely when these multidegrees agree.  A unit
// pivot splits off a contractible two-term free summand.  Repeating until
// no such pivot remains gives a minimal resolution over a field, without
// constructing a polynomial or computing a Groebner basis.
//
// The admissible complex can still have exponentially many faces.  The
// budget bounds constructed cells and stored differential entries, each
// independently; it also guards fill-in during cancellation.  Exceeding
// it is an explicit failure, never a truncated resolution.

#include <algorithm>
#include <climits>
#include <cstdint>
#include <deque>
#include <limits>
#include <set>
#include <stdexcept>
#include <unordered_map>
#include <utility>

namespace monres
{
namespace
{

// Squarefree dispatch may retry a candidate Lyubeznik construction with the
// support-lattice algorithm when only its combinatorial budget is exhausted.
// Other failures, including interruption and arithmetic errors, must escape.
class LyubeznikBudgetExceeded : public std::runtime_error
{
public:
  explicit LyubeznikBudgetExceeded(const char* message)
    : std::runtime_error(message) {}
};

static bool divides(const Degree& divisor, const Degree& multiple)
{
  for (size_t variable = 0; variable < divisor.size(); ++variable)
    if (divisor[variable] > multiple[variable]) return false;
  return true;
}

static void consume(size_t& count, size_t budget, const char* message)
{
  if (siCntrlc) throw std::runtime_error("resolution computation interrupted");
  if (count >= budget) throw LyubeznikBudgetExceeded(message);
  ++count;
}

static void enqueue(int column, std::deque<int>& candidates,
                    std::vector<unsigned char>& queued)
{
  if (!queued[column])
  {
    queued[column] = 1;
    candidates.push_back(column);
  }
}


} // anonymous namespace

namespace squarefree_detail
{

// A support is a variable set, not a set of ideal generators.  In particular,
// dense squarefree ideals do not require enumerating 2^(number of generators).
typedef std::vector<std::uint64_t> Support;

Support supportOf(const Degree& degree)
{
  Support result((degree.size() + 63) / 64, 0);
  for (std::size_t i = 0; i < degree.size(); ++i)
  {
    if (degree[i] != 0 && degree[i] != 1)
      throw std::runtime_error("squarefree resolution requires squarefree generators");
    if (degree[i] != 0)
      result[i / 64] |= std::uint64_t(1) << (i % 64);
  }
  return result;
}

bool contained(const Support& small, const Support& large)
{
  for (std::size_t i = 0; i < small.size(); ++i)
    if ((small[i] & ~large[i]) != 0) return false;
  return true;
}

std::size_t cardinality(const Support& support)
{
  std::size_t result = 0;
  for (std::size_t i = 0; i < support.size(); ++i)
  {
    std::uint64_t word = support[i];
    while (word != 0)
    {
      word &= word - 1;
      ++result;
    }
  }
  return result;
}

Degree degreeOf(const Support& support, std::size_t variables)
{
  Degree result(variables, 0);
  for (std::size_t i = 0; i < variables; ++i)
    result[i] = (support[i / 64] >> (i % 64)) & 1;
  return result;
}

struct SupportOrder
{
  bool operator()(const Support& left, const Support& right) const
  {
    const std::size_t a = cardinality(left);
    const std::size_t b = cardinality(right);
    return a != b ? a < b : left < right;
  }
};

// The squarefree Lyubeznik path uses one machine word whenever possible and
// arbitrary-length word arrays otherwise.  Generator faces and monomial
// supports use the same operations but have independent word counts.
template <typename Mask> struct NativeMaskOps;

// Faces always use generator bits. Non-squarefree labels retain their
// actual exponents, so extracting a differential preserves large powers.
template <> struct NativeMaskOps<Degree>
{
  static Degree zero(std::size_t variables) { return Degree(variables, 0); }
  static void joinInto(Degree& result, const Degree& left, const Degree& right)
  {
    result.resize(left.size());
    for (std::size_t v = 0; v < left.size(); ++v)
      result[v] = std::max(left[v], right[v]);
  }
  static bool contains(const Degree& small, const Degree& large)
  {
    return divides(small, large);
  }
};

template <> struct NativeMaskOps<std::uint64_t>
{
  static std::uint64_t zero(std::size_t) { return 0; }
  static bool empty(std::uint64_t value) { return value == 0; }
  static std::size_t first(std::uint64_t value)
  {
#if defined(__GNUC__) || defined(__clang__)
    return static_cast<std::size_t>(__builtin_ctzll(value));
#else
    std::size_t bit = 0;
    while (((value >> bit) & 1) == 0) ++bit;
    return bit;
#endif
  }
  static void joinInto(std::uint64_t& result, std::uint64_t left, std::uint64_t right)
  {
    result = left | right;
  }
  static bool contains(std::uint64_t small, std::uint64_t large)
  {
    return (small & ~large) == 0;
  }
  static void set(std::uint64_t& value, std::size_t bit)
  {
    value |= std::uint64_t(1) << bit;
  }
  static void clear(std::uint64_t& value, std::size_t bit)
  {
    value &= ~(std::uint64_t(1) << bit);
  }
  static bool popFirst(std::uint64_t& value, std::size_t& bit)
  {
    if (value == 0) return false;
    bit = first(value);
    value &= value - 1;
    return true;
  }
};

template <> struct NativeMaskOps<Support>
{
  static Support zero(std::size_t words) { return Support(words, 0); }
  static bool empty(const Support& value)
  {
    for (std::size_t i = 0; i < value.size(); ++i)
      if (value[i] != 0) return false;
    return true;
  }
  static std::size_t first(const Support& value)
  {
    for (std::size_t word = 0; word < value.size(); ++word)
      if (value[word] != 0)
        return 64 * word + NativeMaskOps<std::uint64_t>::first(value[word]);
    return value.size() * 64;
  }
  static void joinInto(Support& result, const Support& left, const Support& right)
  {
    result.resize(left.size());
    for (std::size_t word = 0; word < result.size(); ++word)
      result[word] = left[word] | right[word];
  }
  static bool contains(const Support& small, const Support& large)
  {
    for (std::size_t word = 0; word < small.size(); ++word)
      if ((small[word] & ~large[word]) != 0) return false;
    return true;
  }
  static void set(Support& value, std::size_t bit)
  {
    value[bit / 64] |= std::uint64_t(1) << (bit % 64);
  }
  static void clear(Support& value, std::size_t bit)
  {
    value[bit / 64] &= ~(std::uint64_t(1) << (bit % 64));
  }
  static bool popFirst(Support& value, std::size_t& bit)
  {
    for (std::size_t word = 0; word < value.size(); ++word)
      if (value[word] != 0)
      {
        const std::size_t local =
          NativeMaskOps<std::uint64_t>::first(value[word]);
        bit = 64 * word + local;
        value[word] &= value[word] - 1;
        return true;
      }
    return false;
  }
};

template <typename Mask> struct NativeMaskHash;

template <> struct NativeMaskHash<std::uint64_t>
{
  std::size_t operator()(std::uint64_t value) const
  {
    value ^= value >> 33;
    value *= UINT64_C(0xff51afd7ed558ccd);
    value ^= value >> 33;
    return static_cast<std::size_t>(value);
  }
};

template <> struct NativeMaskHash<Support>
{
  std::size_t operator()(const Support& value) const
  {
    std::size_t result = value.size();
    for (std::size_t word = 0; word < value.size(); ++word)
      result ^= NativeMaskHash<std::uint64_t>()(value[word])
                + static_cast<std::size_t>(0x9e3779b9U)
                + (result << 6) + (result >> 2);
    return result;
  }
};

struct NativeTerm
{
  int row;
  Scalar coefficient;

  NativeTerm(int r, long value, coeffs field)
    : row(r), coefficient(value, field) {}
  NativeTerm(int r, const Scalar& value) : row(r), coefficient(value) {}
  NativeTerm(int r, Scalar&& value)
    : row(r), coefficient(std::move(value)) {}
};

typedef std::vector<NativeTerm> NativeColumn;

template <typename Mask> struct NativeCell
{
  Mask support;
  NativeColumn boundary;

  explicit NativeCell(const Mask& value) : support(value) {}
  explicit NativeCell(Mask&& value) : support(std::move(value)) {}
};

NativeColumn::iterator nativeFind(NativeColumn& column, int row)
{
  NativeColumn::iterator result = std::lower_bound(
    column.begin(), column.end(), row,
    [](const NativeTerm& term, int value) { return term.row < value; });
  return result != column.end() && result->row == row ? result : column.end();
}

NativeColumn::const_iterator nativeFind(const NativeColumn& column, int row)
{
  NativeColumn::const_iterator result = std::lower_bound(
    column.begin(), column.end(), row,
    [](const NativeTerm& term, int value) { return term.row < value; });
  return result != column.end() && result->row == row ? result : column.end();
}

void nativeAdjustEntryCount(std::size_t oldSize, std::size_t newSize,
                            std::size_t budget, std::size_t& entryCount)
{
  if (newSize > oldSize)
  {
    const std::size_t growth = newSize - oldSize;
    if (growth > budget - entryCount)
      throw LyubeznikBudgetExceeded(
        "monomial resolution exceeded its sparse entry budget during cancellation");
    entryCount += growth;
  }
  else entryCount -= oldSize - newSize;
}

// target <- target - factor*pivot.  Sorted flat columns avoid one allocation
// per coefficient; stale incidence entries are filtered by nativeFind.
void nativeSubtract(NativeColumn& target, const NativeColumn& pivot,
                    const Scalar& factor, int column,
                    std::vector<std::vector<int> >& incidence,
                    coeffs field, std::size_t budget,
                    std::size_t& entryCount)
{
  NativeColumn merged;
  merged.reserve(target.size());
  std::size_t left = 0;
  std::size_t right = 0;
  const auto ensureRoom = [&]()
  {
    if (merged.size() >= target.size()
        && merged.size() - target.size() >= budget - entryCount)
      throw LyubeznikBudgetExceeded(
        "monomial resolution exceeded its sparse entry budget during cancellation");
  };
  while (left < target.size() || right < pivot.size())
  {
    if (((left + right) & 0x3fffU) == 0 && siCntrlc)
      throw std::runtime_error("resolution computation interrupted");
    if (right == pivot.size()
        || (left < target.size() && target[left].row < pivot[right].row))
    {
      ensureRoom();
      merged.push_back(std::move(target[left]));
      ++left;
    }
    else if (left == target.size() || pivot[right].row < target[left].row)
    {
      const Scalar correction = factor * pivot[right].coefficient;
      Scalar value = Scalar(0, field) - correction;
      if (!value.isZero())
      {
        ensureRoom();
        merged.push_back(NativeTerm(pivot[right].row, std::move(value)));
      }
      ++right;
    }
    else
    {
      const Scalar correction = factor * pivot[right].coefficient;
      Scalar value = target[left].coefficient - correction;
      if (!value.isZero())
      {
        ensureRoom();
        merged.push_back(NativeTerm(target[left].row, std::move(value)));
      }
      ++left;
      ++right;
    }
  }

  nativeAdjustEntryCount(target.size(), merged.size(), budget, entryCount);
  left = 0;
  right = 0;
  while (right < merged.size())
  {
    while (left < target.size() && target[left].row < merged[right].row) ++left;
    if (left == target.size() || merged[right].row < target[left].row)
      incidence[merged[right].row].push_back(column);
    ++right;
  }
  target.swap(merged);
}

template <typename Mask>
bool nativeHasUnit(const NativeCell<Mask>& column,
                   const std::vector<NativeCell<Mask> >& rows,
                   const std::vector<unsigned char>& rowAlive)
{
  for (NativeColumn::const_iterator term = column.boundary.begin();
       term != column.boundary.end(); ++term)
    if (rowAlive[term->row] && column.support == rows[term->row].support)
      return true;
  return false;
}

// Minimize one differential, compact both adjacent modules, and return the
// old-column to surviving-column map.  Incidence lists allow stale entries;
// exact membership is checked before every use, avoiding tree nodes entirely.
template <typename Mask>
std::vector<int> nativeCancelLayer(std::vector<NativeCell<Mask> >& rows,
                                   std::vector<NativeCell<Mask> >& columns,
                                   coeffs field, std::size_t budget,
                                   std::size_t& entryCount)
{
  std::vector<std::vector<int> > incidence(rows.size());
  std::deque<int> candidates;
  std::vector<unsigned char> queued(columns.size(), 0);
  std::vector<unsigned char> rowAlive(rows.size(), 1);
  std::vector<unsigned char> columnAlive(columns.size(), 1);

  for (std::size_t column = 0; column < columns.size(); ++column)
  {
    for (NativeColumn::const_iterator term = columns[column].boundary.begin();
         term != columns[column].boundary.end(); ++term)
      incidence[term->row].push_back(static_cast<int>(column));
    if (nativeHasUnit(columns[column], rows, rowAlive))
      enqueue(static_cast<int>(column), candidates, queued);
  }

  std::vector<unsigned int> visited(columns.size(), 0);
  unsigned int visit = 0;
  while (!candidates.empty())
  {
    if (siCntrlc) throw std::runtime_error("resolution computation interrupted");
    const int pivotColumn = candidates.front();
    candidates.pop_front();
    queued[pivotColumn] = 0;
    if (!columnAlive[pivotColumn]) continue;

    NativeCell<Mask>& pivotCell = columns[pivotColumn];
    int pivotRow = -1;
    std::size_t smallestIncidence =
      std::numeric_limits<std::size_t>::max();
    for (NativeColumn::const_iterator term = pivotCell.boundary.begin();
         term != pivotCell.boundary.end(); ++term)
      if (rowAlive[term->row]
          && pivotCell.support == rows[term->row].support
          && incidence[term->row].size() < smallestIncidence)
      {
        pivotRow = term->row;
        smallestIncidence = incidence[term->row].size();
      }
    if (pivotRow < 0) continue;

    const Scalar unit = nativeFind(pivotCell.boundary, pivotRow)->coefficient;
    if (++visit == 0)
    {
      std::fill(visited.begin(), visited.end(), 0);
      ++visit;
    }
    std::vector<int> targets;
    targets.reserve(incidence[pivotRow].size());
    for (std::size_t i = 0; i < incidence[pivotRow].size(); ++i)
    {
      const int target = incidence[pivotRow][i];
      if (!columnAlive[target] || visited[target] == visit) continue;
      if (nativeFind(columns[target].boundary, pivotRow)
          == columns[target].boundary.end()) continue;
      visited[target] = visit;
      targets.push_back(target);
    }

    for (std::size_t i = 0; i < targets.size(); ++i)
    {
      const int targetColumn = targets[i];
      if (targetColumn == pivotColumn) continue;
      NativeColumn& target = columns[targetColumn].boundary;
      const Scalar factor = nativeFind(target, pivotRow)->coefficient / unit;
      nativeSubtract(target, pivotCell.boundary, factor, targetColumn,
                     incidence, field, budget, entryCount);
      if (nativeHasUnit(columns[targetColumn], rows, rowAlive))
        enqueue(targetColumn, candidates, queued);
    }

    entryCount -= pivotCell.boundary.size();
    pivotCell.boundary.clear();
    columnAlive[pivotColumn] = 0;
    rowAlive[pivotRow] = 0;
    entryCount -= rows[pivotRow].boundary.size();
    rows[pivotRow].boundary.clear();
  }

  std::vector<int> rowNumber(rows.size(), -1);
  std::vector<NativeCell<Mask> > compactRows;
  compactRows.reserve(rows.size());
  for (std::size_t row = 0; row < rows.size(); ++row)
    if (rowAlive[row])
    {
      rowNumber[row] = static_cast<int>(compactRows.size());
      compactRows.push_back(std::move(rows[row]));
    }

  std::vector<int> columnNumber(columns.size(), -1);
  std::vector<NativeCell<Mask> > compactColumns;
  compactColumns.reserve(columns.size());
  for (std::size_t column = 0; column < columns.size(); ++column)
    if (columnAlive[column])
    {
      NativeCell<Mask> next(std::move(columns[column].support));
      next.boundary.reserve(columns[column].boundary.size());
      for (NativeColumn::iterator term = columns[column].boundary.begin();
           term != columns[column].boundary.end(); ++term)
      {
        const int row = rowNumber[term->row];
        if (row < 0)
        {
          --entryCount;
          continue;
        }
        next.boundary.push_back(NativeTerm(row, std::move(term->coefficient)));
      }
      columnNumber[column] = static_cast<int>(compactColumns.size());
      compactColumns.push_back(std::move(next));
    }

  rows.swap(compactRows);
  columns.swap(compactColumns);
  return columnNumber;
}

template <typename Label>
class EarlierDivisor
{
  const std::vector<Label>& generators;
public:
  explicit EarlierDivisor(const std::vector<Label>& labels) : generators(labels) {}
  bool found(std::size_t next, const Label&, const Label& joined) const
  {
    for (std::size_t i = 0; i < next; ++i)
      if (NativeMaskOps<Label>::contains(generators[i], joined)) return true;
    return false;
  }
};

template <>
class EarlierDivisor<std::uint64_t>
{
  const std::vector<std::uint64_t>& generators;
  std::vector<std::uint64_t> blockers;
public:
  explicit EarlierDivisor(const std::vector<std::uint64_t>& labels)
    : generators(labels)
  {
    for (std::uint64_t edge : labels)
    {
      const std::uint64_t remaining = edge & (edge - 1);
      if (remaining == 0 || (remaining & (remaining - 1)) != 0) return;
    }
    std::uint64_t neighbors[64] = {};
    blockers.reserve(labels.size());
    for (std::uint64_t edge : labels)
    {
      const std::size_t a = NativeMaskOps<std::uint64_t>::first(edge);
      const std::size_t b = NativeMaskOps<std::uint64_t>::first(edge & (edge - 1));
      blockers.push_back(neighbors[a] | neighbors[b]);
      neighbors[a] |= std::uint64_t(1) << b;
      neighbors[b] |= std::uint64_t(1) << a;
    }
  }
  bool found(std::size_t next, std::uint64_t suffix, std::uint64_t joined) const
  {
    // An admissible suffix contains no edge earlier than next.  The newly
    // covered earlier edges must therefore join an endpoint to the suffix.
    if (!blockers.empty()) return (blockers[next] & suffix) != 0;
    for (std::size_t i = 0; i < next; ++i)
      if (NativeMaskOps<std::uint64_t>::contains(generators[i], joined)) return true;
    return false;
  }
};

template <typename VariableMask, typename FaceMask, typename Emit>
void nativeLyubeznik(
  const std::vector<VariableMask>& generatorSupports,
  const std::vector<int>& generatorOrder,
  std::size_t labelSize,
  std::size_t faceWords, coeffs field, std::size_t budget, Emit& emit)
{
  typedef std::unordered_map<FaceMask, int, NativeMaskHash<FaceMask> >
    FaceIndices;
  typedef NativeCell<VariableMask> MaskCell;
  typedef std::vector<MaskCell> MaskLayer;

  const std::size_t generators = generatorSupports.size();
  std::size_t cellCount = 1;
  std::size_t entryCount = 0;
  const EarlierDivisor<VariableMask> earlierDivisor(generatorSupports);
  MaskLayer pending;
  pending.push_back(MaskCell(NativeMaskOps<VariableMask>::zero(labelSize)));

  std::vector<FaceMask> previousFaces(
    1, NativeMaskOps<FaceMask>::zero(faceWords));
  std::vector<VariableMask> previousSupports(
    1, NativeMaskOps<VariableMask>::zero(labelSize));
  std::vector<int> previousToPending(1, 0);

  for (std::size_t layer = 1; !previousFaces.empty(); ++layer)
  {
    FaceIndices previousIndices;
    previousIndices.reserve(previousFaces.size());
    for (std::size_t index = 0; index < previousFaces.size(); ++index)
      previousIndices.insert(std::make_pair(
        previousFaces[index], static_cast<int>(index)));

    std::vector<FaceMask> nextFaces;
    std::vector<VariableMask> nextSupports;
    MaskLayer nextCells;
    VariableMask support;
    for (std::size_t suffix = 0; suffix < previousFaces.size(); ++suffix)
    {
      const std::size_t first = NativeMaskOps<FaceMask>::empty(
        previousFaces[suffix]) ? generators
                               : NativeMaskOps<FaceMask>::first(previousFaces[suffix]);
      for (std::size_t generator = 0; generator < first; ++generator)
      {
        NativeMaskOps<VariableMask>::joinInto(
          support, previousSupports[suffix], generatorSupports[generator]);
        if (earlierDivisor.found(generator, previousSupports[suffix], support))
          continue;

        consume(cellCount, budget,
                "monomial resolution exceeded its cell budget");
        if (nextCells.size() >= static_cast<std::size_t>(INT_MAX))
          throw std::runtime_error(
            "too many cells for monomial resolution indices");

        FaceMask face(previousFaces[suffix]);
        NativeMaskOps<FaceMask>::set(face, generator);
        MaskCell cell(support);
        FaceMask remaining(face);
        std::size_t removed = 0;
        std::size_t position = 0;
        while (NativeMaskOps<FaceMask>::popFirst(remaining, removed))
        {
          FaceMask facet(face);
          NativeMaskOps<FaceMask>::clear(facet, removed);
          typename FaceIndices::const_iterator row = previousIndices.find(facet);
          if (row == previousIndices.end())
            throw std::runtime_error(
              "internal error: missing admissible Lyubeznik facet");
          const int activeRow = previousToPending[row->second];
          if (activeRow >= 0)
          {
            consume(entryCount, budget,
                    "monomial resolution exceeded its sparse entry budget");
            cell.boundary.push_back(NativeTerm(
              activeRow, (position % 2 == 0) ? 1 : -1, field));
          }
          ++position;
        }
        std::sort(cell.boundary.begin(), cell.boundary.end(),
          [](const NativeTerm& left, const NativeTerm& right)
          { return left.row < right.row; });
        nextFaces.push_back(std::move(face));
        nextSupports.push_back(std::move(support));
        nextCells.push_back(std::move(cell));
      }
    }

    if (nextCells.empty())
    {
      emit(pending);
      break;
    }

    std::vector<int> nextToPending(nextCells.size());
    if (layer == 1)
    {
      emit(pending);
      if (generatorOrder.empty())
        for (std::size_t i = 0; i < nextToPending.size(); ++i)
          nextToPending[i] = static_cast<int>(i);
      else {
        // Enumerate raw faces in the chosen order, but keep the augmentation
        // and the row indices of its syzygies in canonical generator order.
        std::vector<int> inverse(generatorOrder.size());
        for (std::size_t i=0;i<generatorOrder.size();++i)
          inverse[generatorOrder[i]]=static_cast<int>(i);
        MaskLayer canonical;
        canonical.reserve(nextCells.size());
        for (int i:inverse) canonical.push_back(std::move(nextCells[i]));
        nextCells.swap(canonical);
        nextToPending=generatorOrder;
      }
    }
    else
    {
      nextToPending = nativeCancelLayer(
        pending, nextCells, field, budget, entryCount);
      emit(pending);
    }
    pending.swap(nextCells);
    previousFaces.swap(nextFaces);
    previousSupports.swap(nextSupports);
    previousToPending.swap(nextToPending);
  }

}

template <typename Emit>
void squarefreeLyubeznik(const std::vector<Support>& generators,
                         const std::vector<int>& order,
                         std::size_t variables, coeffs field,
                         std::size_t budget, Emit& emit)
{
  const std::size_t variableWords = (variables + 63) / 64;
  const std::size_t faceWords = (generators.size() + 63) / 64;
  if (variables <= 64)
  {
    std::vector<std::uint64_t> compact;
    compact.reserve(generators.size());
    for (std::size_t i = 0; i < generators.size(); ++i)
      compact.push_back(generators[i].empty() ? 0 : generators[i][0]);
    if (generators.size() <= 64)
      return nativeLyubeznik<std::uint64_t, std::uint64_t>(
        compact, order, variableWords, faceWords, field, budget, emit);
    return nativeLyubeznik<std::uint64_t, Support>(
      compact, order, variableWords, faceWords, field, budget, emit);
  }
  if (generators.size() <= 64)
    return nativeLyubeznik<Support, std::uint64_t>(
      generators, order, variableWords, faceWords, field, budget, emit);
  return nativeLyubeznik<Support, Support>(
    generators, order, variableWords, faceWords, field, budget, emit);
}

// Account for simultaneously stored coefficients, including copies used by
// echelon bases and lifted columns.  Scalar arithmetic itself has O(1) live
// temporaries; large coefficient bit sizes are controlled by the coefficient
// field rather than this combinatorial limit.
struct SparseBudget
{
  std::size_t live;
  std::size_t limit;

  SparseBudget(std::size_t initial, std::size_t maximum)
    : live(initial), limit(maximum)
  {
    if (live > limit)
      throw std::runtime_error("squarefree resolution coefficient storage exceeds budget");
  }

  void grow(std::size_t count)
  {
    if (siCntrlc) throw std::runtime_error("resolution computation interrupted");
    if (count > limit - live)
      throw std::runtime_error("squarefree resolution coefficient fill-in exceeds budget");
    live += count;
  }

  void release(std::size_t count) { live -= count; }
};

void addScaled(Column& target, const Column& source, const Scalar& factor,
               SparseBudget& storage)
{
  if (factor.isZero()) return;
  for (Column::const_iterator it = source.begin(); it != source.end(); ++it)
  {
    const Scalar term = it->second * factor;
    if (term.isZero()) continue;
    Column::iterator old = target.find(it->first);
    if (old == target.end())
    {
      storage.grow(1);
      target.insert(std::make_pair(it->first, term));
    }
    else
    {
      const Scalar sum = old->second + term;
      if (sum.isZero())
      {
        target.erase(old);
        storage.release(1);
      }
      else old->second = sum;
    }
  }
}

void normalize(Column& column, const Scalar& pivot)
{
  for (Column::iterator it = column.begin(); it != column.end(); ++it)
    it->second = it->second / pivot;
}

// Column echelon form over the actual coefficient field.  No integer ranks
// are cached: the construction must also detect characteristic-dependent
// squarefree Betti numbers.
typedef std::map<int, Column> Echelon;

void reduce(Column& vector, const Echelon& basis, const Scalar& zero,
            SparseBudget& storage)
{
  while (!vector.empty())
  {
    const Echelon::const_iterator pivot = basis.find(vector.begin()->first);
    if (pivot == basis.end()) return;
    const Scalar factor = zero - vector.begin()->second;
    addScaled(vector, pivot->second, factor, storage);
  }
}

bool insert(Column& vector, Echelon& basis, const Scalar& zero,
            SparseBudget& storage)
{
  reduce(vector, basis, zero, storage);
  if (vector.empty()) return false;
  const Scalar pivot = vector.begin()->second;
  normalize(vector, pivot);
  storage.grow(vector.size());
  basis.insert(std::make_pair(vector.begin()->first, vector));
  return true;
}

struct LiftedColumn
{
  Column image;
  Column preimage;
};

typedef std::map<int, LiftedColumn> LiftedEchelon;

void reduceLifted(Column& image, Column& preimage,
                  const LiftedEchelon& basis, const Scalar& zero,
                  SparseBudget& storage)
{
  while (!image.empty())
  {
    const LiftedEchelon::const_iterator pivot = basis.find(image.begin()->first);
    if (pivot == basis.end()) return;
    const Scalar factor = zero - image.begin()->second;
    addScaled(image, pivot->second.image, factor, storage);
    addScaled(preimage, pivot->second.preimage, factor, storage);
  }
}

std::vector<Support> supportLattice(const std::vector<Support>& generators,
                                    std::size_t words, std::size_t budget)
{
  std::vector<Support> result(1, Support(words, 0));
  std::set<Support> seen;
  seen.insert(result[0]);
  for (std::size_t i = 0; i < generators.size(); ++i)
  {
    if (siCntrlc) throw std::runtime_error("resolution computation interrupted");
    const std::size_t oldSize = result.size();
    for (std::size_t j = 0; j < oldSize; ++j)
    {
      Support joined(result[j]);
      for (std::size_t k = 0; k < words; ++k) joined[k] |= generators[i][k];
      if (seen.insert(joined).second)
      {
        if (result.size() >= budget)
          throw std::runtime_error("squarefree resolution support lattice exceeds budget");
        result.push_back(joined);
      }
    }
  }
  std::sort(result.begin(), result.end(), SupportOrder());
  return result;
}

bool preferLyubeznik(const std::vector<Support>& generators)
{
  bool atMostQuadratic = true;
  bool pairwiseDisjoint = true;
  Support used(generators[0].size(), 0);
  for (std::size_t i = 0; i < generators.size(); ++i)
  {
    if (cardinality(generators[i]) > 2) atMostQuadratic = false;
    for (std::size_t word = 0; word < used.size(); ++word)
    {
      if ((used[word] & generators[i][word]) != 0) pairwiseDisjoint = false;
      used[word] |= generators[i][word];
    }
  }
  return atMostQuadratic || pairwiseDisjoint;
}

} // namespace squarefree_detail

static Complex supportResolution(const std::vector<Degree>& generators,
                                 const std::vector<squarefree_detail::Support>& generatorSupports,
                                 coeffs field, std::size_t budget)
{
  using namespace squarefree_detail;
  const std::size_t variables = generators.empty() ? 0 : generators[0].size();
  if (budget == 0 || generators.size() >= budget)
    throw std::runtime_error("squarefree resolution cells exceed budget");
  if (generators.size() > static_cast<std::size_t>(std::numeric_limits<int>::max()))
    throw std::runtime_error("squarefree resolution has too many generators");

  const Scalar zero(0, field);
  const Scalar one(1, field);
  Complex result(1);
  Cell ringCell;
  ringCell.degree = Degree(variables, 0);
  result[0].push_back(ringCell);
  if (generators.empty()) return result;

  result.push_back(std::vector<Cell>());
  for (std::size_t i = 0; i < generators.size(); ++i)
  {
    Cell generator;
    generator.degree = generators[i];
    generator.boundary.insert(std::make_pair(0, one));
    result[1].push_back(generator);
  }

  // Minimal input containing 1 consists of that generator alone.  Principal
  // ideals likewise already have their complete free resolution.
  if (generators.size() == 1) return result;

  const std::vector<Support> lattice = supportLattice(
    generatorSupports, (variables + 63) / 64, budget);
  std::vector<Support> sourceSupports = generatorSupports;
  std::size_t cells = generators.size() + 1;
  std::size_t persistentEntries = generators.size();

  // F_0 = R.  At degree alpha, homogenization identifies (F_i)_alpha
  // with a vector space on cells whose supports lie in alpha, and identifies
  // its differential with the stored coefficient columns.  Extend the
  // boundaries already generated in smaller supports to a basis of the
  // kernel.  These complements are precisely minimal new syzygy generators.
  // Taylor's resolution shows that all required degrees lie in the lcm
  // lattice; Hilbert's syzygy theorem bounds the final index by variables.
  for (std::size_t level = 2; level <= variables; ++level)
  {
    const std::vector<Cell>& sources = result[level - 1];
    std::vector<Cell> next;
    std::vector<Support> nextSupports;
    for (std::size_t a = 0; a < lattice.size(); ++a)
    {
      if (siCntrlc) throw std::runtime_error("resolution computation interrupted");
      const Support& alpha = lattice[a];
      if (cardinality(alpha) < level) continue;

      std::vector<int> active;
      for (std::size_t j = 0; j < sources.size(); ++j)
        if (contained(sourceSupports[j], alpha)) active.push_back(static_cast<int>(j));
      if (active.size() < 2) continue;

      SparseBudget storage(persistentEntries, budget);
      Echelon boundaries;
      for (std::size_t j = 0; j < next.size(); ++j)
        if (contained(nextSupports[j], alpha))
        {
          storage.grow(next[j].boundary.size());
          Column boundary(next[j].boundary);
          insert(boundary, boundaries, zero, storage);
          storage.release(boundary.size());
        }

      // Pivot positions of the boundary echelon basis can be omitted: the
      // other coordinate vectors span a complement Q to its image B.  Since
      // B consists of cycles, ker(D|Q) is the required quotient ker(D)/B.
      std::vector<int> complement;
      for (std::size_t j = 0; j < active.size(); ++j)
        if (boundaries.find(active[j]) == boundaries.end())
          complement.push_back(active[j]);
      if (complement.size() < 2) continue;

      LiftedEchelon imageBasis;
      for (std::size_t j = 0; j < complement.size(); ++j)
      {
        storage.grow(sources[complement[j]].boundary.size() + 1);
        Column image(sources[complement[j]].boundary);
        Column preimage;
        preimage.insert(std::make_pair(complement[j], one));
        reduceLifted(image, preimage, imageBasis, zero, storage);
        if (!image.empty())
        {
          const int row = image.begin()->first;
          const Scalar pivot = image.begin()->second;
          normalize(image, pivot);
          normalize(preimage, pivot);
          LiftedColumn& lifted = imageBasis.insert(
            std::make_pair(row, LiftedColumn())).first->second;
          lifted.image.swap(image);
          lifted.preimage.swap(preimage);
        }
        else if (insert(preimage, boundaries, zero, storage))
        {
          if (cells >= budget ||
              next.size() >= static_cast<std::size_t>(std::numeric_limits<int>::max()))
            throw std::runtime_error("squarefree resolution cells exceed budget");
          ++cells;
          persistentEntries += preimage.size();
          Cell syzygy;
          syzygy.degree = degreeOf(alpha, variables);
          syzygy.boundary.swap(preimage);
          next.push_back(Cell());
          next.back().degree.swap(syzygy.degree);
          next.back().boundary.swap(syzygy.boundary);
          nextSupports.push_back(alpha);
        }
      }
    }
    if (next.empty()) break;
    result.push_back(std::vector<Cell>());
    result.back().swap(next);
    sourceSupports.swap(nextSupports);
  }
  return result;
}

} // namespace monres

// Fast path for regular linear quotients: Herzog--Takayama, "Resolutions by
// mapping cones", HHA 4(2) (2002), Lemma 1.5, Definition 1.9, Theorem 1.12.
// Primary source: https://emis.de/ft/51840
// This fragment follows the shared Scalar/Cell/Complex declarations.
#include <algorithm>
#include <climits>
#include <limits>
#include <map>
#include <stdexcept>
#include <utility>
#include <vector>

namespace monres {
namespace regular_detail {

using Subset = std::vector<int>;

struct Data {
  std::vector<Subset> sets;
  std::vector<std::map<int, int> > decomposition;
  size_t maxSet = 0;
  size_t cells = 0;
  size_t entries = 0;
};

static void addCount(size_t& value,size_t add,size_t budget,const char* message) {
  if(add>budget-value) throw std::runtime_error(message);
  value+=add;
}

static size_t powerOfTwo(size_t exponent,size_t limit,const char* message) {
  size_t value=1;
  for(size_t i=0;i<exponent;++i) {
    if(value>limit/2) throw std::runtime_error(message);
    value*=2;
  }
  return value;
}

// For an equigenerated ideal in descending lex order, let m be the largest
// variable index in u. Any earlier generator first exceeds u at an index s<m
// (outside supp(u) if all generators are squarefree). If x_s*u/x_m is present
// for every such s, these variables generate the colon: each covers all
// earlier generators whose first excess is s. Moreover x_s*u/x_m is the
// lex-largest degree-d divisor of x_s*u, hence its earliest generator.
static bool stableExchanges(const std::vector<Degree>& generators, size_t j,
                            bool squarefree, std::map<int,int>& decomposition)
{
  const Degree& u=generators[j];
  size_t m=u.size()-1;
  while (u[m]==0) --m; // positive total degree was checked by the caller
  Degree exchange=u;
  --exchange[m];
  const auto stop=generators.begin()+j;
  for (size_t s=0; s<m; ++s) {
    if (squarefree && u[s]!=0) continue;
    if (u[s]==std::numeric_limits<long>::max()) return false;
    ++exchange[s];
    const auto divisor=std::lower_bound(generators.begin(),stop,exchange,
        [](const Degree& a,const Degree& b) { return a>b; });
    if (divisor==stop || *divisor!=exchange) return false;
    decomposition.emplace_hint(decomposition.end(),static_cast<int>(s),
                               static_cast<int>(divisor-generators.begin()));
    --exchange[s];
  }
  return true;
}

} // namespace regular_detail

bool regularQuotientData(const std::vector<Degree>& generators,
                         size_t budget, regular_detail::Data& result) {
  using namespace regular_detail;
  if (generators.empty()) return false;
  const size_t variables = generators.front().size();
  const size_t count = generators.size();
  if (count >= static_cast<size_t>(INT_MAX) || variables > static_cast<size_t>(INT_MAX))
    throw std::runtime_error("regular quotient resolution exceeds index range");
  if (budget == 0 || count >= budget)
    throw std::runtime_error("regular quotient resolution exceeds cell budget");

  // Nondecreasing generator degrees are required for minimality.  Check this
  // rather than relying on the caller's sorting convention.  An overflow in
  // this optional recognition path is a failure to recognize, not a result.
  unsigned long long previousDegree = 0;
  bool equigeneratedLex = true;
  bool squarefree = true;
  for (size_t j = 0; j < count; ++j) {
    if (generators[j].size() != variables) return false;
    unsigned long long total = 0;
    for (long exponent : generators[j]) {
      if (exponent < 0 || static_cast<unsigned long long>(exponent) >
          std::numeric_limits<unsigned long long>::max() - total) return false;
      total += static_cast<unsigned long long>(exponent);
      if (exponent>1) squarefree=false;
    }
    if (total == 0 || total < previousDegree) return false;
    if (j>0 && (total!=previousDegree || !(generators[j-1]>generators[j])))
      equigeneratedLex=false;
    previousDegree = total;
  }

  std::vector<Subset> sets(count);
  std::vector<std::map<int, int>> decomposition(count);
  for (size_t j = 1; j < count; ++j) {
    if(siCntrlc) throw std::runtime_error("resolution computation interrupted");
    const bool stable=equigeneratedLex &&
        stableExchanges(generators,j,squarefree,decomposition[j]);
    if (!stable) decomposition[j].clear(); // discard an incomplete exchange set
    // q_i=u_i/gcd(u_i,u_j) generates the colon.  Record every q_i=x_s;
    // its earliest occurrence is exactly g(x_s*u_j), since the input is
    // minimal and hence no q_i is 1.
    for (size_t i = 0; !stable && i < j; ++i) {
      int singleton = -1;
      bool nonlinear = false;
      for (size_t v = 0; v < variables; ++v) {
        if (generators[i][v] <= generators[j][v]) continue;
        const long difference = generators[i][v] - generators[j][v];
        if (difference != 1 || singleton >= 0) { nonlinear = true; break; }
        singleton = static_cast<int>(v);
      }
      if (!nonlinear && singleton < 0) return false; // nonminimal input
      if (!nonlinear) decomposition[j].insert(std::make_pair(singleton, static_cast<int>(i)));
    }
    for (const auto& term : decomposition[j]) sets[j].push_back(term.first);

    // The colon is generated by variables iff every q_i is divisible by at
    // least one of the variable generators just collected.
    for (size_t i = 0; !stable && i < j; ++i) {
      bool covered = false;
      for (int s : sets[j])
        if (generators[i][s] > generators[j][s]) { covered = true; break; }
      if (!covered) return false;
    }

    // This is precisely regularity of the earliest-divisor decomposition
    // function.  Linear quotients alone do not justify the explicit formula.
    for (const auto& term : decomposition[j]) {
      const Subset& target = sets[term.second];
      if (!std::includes(sets[j].begin(), sets[j].end(), target.begin(), target.end()))
        return false;
    }
    for(int variable:sets[j])
      if(generators[j][variable]==std::numeric_limits<long>::max())
        throw std::runtime_error("exponent overflow in regular quotient resolution");
  }

  // Exact cell count: 1 + sum_j 2^|set(u_j)|.  Check by bounded doubling,
  // avoiding a machine-word limitation on the number of variables.
  size_t cells = 1;
  size_t maxSet = 0;
  for (const Subset& set : sets) {
    size_t subsets = 1;
    for (size_t k = 0; k < set.size(); ++k) {
      if (subsets > (budget - cells) / 2)
        throw std::runtime_error("regular quotient resolution exceeds cell budget");
      subsets *= 2;
    }
    if (subsets > budget - cells)
      throw std::runtime_error("regular quotient resolution exceeds cell budget");
    cells += subsets;
    maxSet = std::max(maxSet, set.size());
  }

  // Count formula terms without constructing a single basis cell.  The first
  // summand contributes q*2^(q-1) terms for a q-variable colon set.  For the
  // decomposition term indexed by s, the facet is an arbitrary subset of
  // set(g(s*u_j)) not containing s.
  size_t entries=count;
  for(size_t j=0;j<count;++j) {
    const size_t q=sets[j].size();
    if(q!=0) {
      const size_t half=powerOfTwo(q-1,budget,
        "regular quotient resolution exceeds sparse entry budget");
      if(q>budget/half) throw std::runtime_error(
        "regular quotient resolution exceeds sparse entry budget");
      addCount(entries,q*half,budget,
        "regular quotient resolution exceeds sparse entry budget");
    }
    for(const auto& term:decomposition[j]) {
      size_t exponent=sets[term.second].size();
      if(std::binary_search(sets[term.second].begin(),sets[term.second].end(),term.first))
        --exponent;
      addCount(entries,powerOfTwo(exponent,budget,
          "regular quotient resolution exceeds sparse entry budget"),budget,
        "regular quotient resolution exceeds sparse entry budget");
    }
  }
  result.sets.swap(sets);
  result.decomposition.swap(decomposition);
  result.maxSet=maxSet;
  result.cells=cells;
  result.entries=entries;
  return true;
}

} // namespace monres

#include "Singular/libsingular.h"
#include "Singular/blackbox.h"
#include "Singular/lists.h"
#include "Singular/mod_lib.h"
#include "kernel/GBEngine/syz.h"
#include "misc/options.h"
#include <algorithm>
#include <cstdint>
#include <memory>
#include <sstream>
#include <limits>

namespace monres {
namespace {

// The builders use editable sparse maps. Finished objects use compressed sparse
// columns, with one shared coefficient field and no polynomial or map objects.
// A squarefree label takes ceil(nvars/64) words rather than nvars exponents.
// Regular-linear-quotient resolutions are smaller still: their maps are kept
// as the Herzog--Takayama formula, not as enumerated sparse columns.

struct RegularFormula {
  bool squarefree = false;
  size_t variables = 0;
  size_t generators = 0;
  size_t entries = 0;
  std::vector<long> generatorDegrees;
  std::vector<uint64_t> generatorSupports;
  std::vector<size_t> colonStarts;
  std::vector<int> colonVariables;
  std::vector<int> decomposition;
  std::vector<int> quotientVariables; // -1 when x_s*u/g(x_s*u) is nonlinear
  std::vector<std::vector<size_t> > combinations;
  // offsets[p][j] is the first cell belonging to generator j in F_p.
  std::vector<std::vector<size_t> > offsets;

  size_t words() const { return (variables+63)/64; }
  size_t colonSize(size_t j) const { return colonStarts[j+1]-colonStarts[j]; }
  size_t choose(size_t n,size_t k) const {
    return k<=n && n<combinations.size() ? combinations[n][k] : 0;
  }
  long generatorExponent(size_t j,size_t v) const {
    if(!squarefree) return generatorDegrees[j*variables+v];
    return (generatorSupports[j*words()+v/64]>>(v%64))&1;
  }
  std::pair<size_t,size_t> ownerAndLocal(size_t p,size_t column) const {
    if(p==0 || p>=offsets.size() || column>=offsets[p].back())
      throw std::runtime_error("regular quotient cell outside its resolution");
    const std::vector<size_t>& level=offsets[p];
    const auto stop=std::upper_bound(level.begin(),level.end(),column);
    const size_t j=static_cast<size_t>(stop-level.begin()-1);
    return std::make_pair(j,column-level[j]);
  }
  std::vector<size_t> subset(size_t p,size_t column) const {
    const std::pair<size_t,size_t> owner=ownerAndLocal(p,column);
    const size_t n=colonSize(owner.first),k=p-1;
    size_t rank=owner.second,candidate=0;
    std::vector<size_t> result;
    result.reserve(k);
    for(size_t i=0;i<k;++i) {
      for(;;++candidate) {
        const size_t block=choose(n-candidate-1,k-i-1);
        if(rank<block) { result.push_back(candidate++); break; }
        rank-=block;
      }
    }
    return result;
  }
};

struct PackedLayer {
  size_t rank = 0;
  std::vector<long> degrees;
  std::vector<uint64_t> supports;
  std::vector<size_t> starts;
  std::vector<int> rows;
  // A layer whose coefficients are all +1/-1 stores one bit per entry.
  // Otherwise values owns the general coefficient-field elements.  This is
  // deliberately a per-layer choice: generic elimination may produce
  // arbitrary scalars in one map while another map remains signed.
  bool signedCoefficients = false;
  std::vector<uint64_t> negative;
  std::vector<number> values;
};
struct PackedComplex {
  ring owner;
  bool squarefree;
  const char* method;
  std::vector<PackedLayer> layers;
  std::unique_ptr<RegularFormula> regular;
  PackedComplex(ring r, bool sf,const char* algorithm): owner(rIncRefCnt(r)), squarefree(sf), method(algorithm) {}
  PackedComplex(const PackedComplex&) = delete;
  PackedComplex& operator=(const PackedComplex&) = delete;
  ~PackedComplex() {
    for (auto& l: layers)
      for (auto& n: l.values) n_Delete(&n,owner->cf);
    rKill(owner);
  }
  long exponent(size_t p,size_t c,int v) const {
    if(regular) {
      if(p==0) return 0;
      const std::pair<size_t,size_t> owner=regular->ownerAndLocal(p,c);
      const size_t j=owner.first;
      bool selected=false;
      for(size_t candidate:regular->subset(p,c)) {
        if(static_cast<size_t>(regular->colonVariables[regular->colonStarts[j]+candidate])
           ==static_cast<size_t>(v)) selected=true;
      }
      const long base=regular->generatorExponent(j,v);
      if(selected && base==std::numeric_limits<long>::max())
        throw std::runtime_error("exponent overflow in regular quotient resolution");
      return base+(selected?1:0);
    }
    const PackedLayer& l=layers[p];
    if (!squarefree) return l.degrees[c*owner->N+v];
    const size_t words=(owner->N+63)/64;
    return (l.supports[c*words+v/64]>>(v%64))&1;
  }
  size_t entries() const {
    if(regular) return regular->entries;
    size_t n=0; for (const auto& l:layers) n+=l.rows.size(); return n;
  }
  size_t payloadBytes() const {
    size_t n=0;
    if(regular) {
      n+=regular->generatorDegrees.size()*sizeof(long)
        +regular->generatorSupports.size()*sizeof(uint64_t)
        +regular->colonStarts.size()*sizeof(size_t)
        +regular->colonVariables.size()*sizeof(int)
        +(regular->decomposition.size()+regular->quotientVariables.size())*sizeof(int);
      for(const auto& offset:regular->offsets) n+=offset.size()*sizeof(size_t);
      for(const auto& row:regular->combinations) n+=row.size()*sizeof(size_t);
    }
    for (const auto& l:layers)
      n+=l.degrees.size()*sizeof(long)+l.supports.size()*sizeof(uint64_t)
        +l.starts.size()*sizeof(size_t)+l.rows.size()*sizeof(int)
        +l.negative.size()*sizeof(uint64_t)+l.values.size()*sizeof(number);
    return n;
  }
};
using Box=std::shared_ptr<const PackedComplex>;
static int boxType=0;

// Keep finished Lyubeznik labels and sorted terms in their native
// representation until writing the final arrays.
struct LayerPacker {
  PackedComplex& box;
  const coeffs field;
  explicit LayerPacker(PackedComplex& result) : box(result), field(result.owner->cf) {}

  static const Degree& label(const Cell& cell) { return cell.degree; }
  template<class Label>
  static const Label& label(const squarefree_detail::NativeCell<Label>& cell) {
    return cell.support;
  }
  static int row(const Column::value_type& term) { return term.first; }
  static int row(const squarefree_detail::NativeTerm& term) { return term.row; }
  static Scalar& coefficient(Column::value_type& term) { return term.second; }
  static Scalar& coefficient(squarefree_detail::NativeTerm& term) { return term.coefficient; }

  void appendLabel(PackedLayer& layer, const Degree& degree) const {
    if (!box.squarefree) {
      layer.degrees.insert(layer.degrees.end(),degree.begin(),degree.end());
      return;
    }
    // The support lattice builder supplies dense labels.
    const size_t offset=layer.supports.size();
    layer.supports.resize(offset+(degree.size()+63)/64,0);
    for (size_t v=0;v<degree.size();++v)
      if (degree[v]) layer.supports[offset+v/64]|=uint64_t(1)<<(v%64);
  }
  static void appendLabel(PackedLayer& layer, std::uint64_t mask) {
    layer.supports.push_back(mask);
  }
  static void appendLabel(PackedLayer& layer, const squarefree_detail::Support& mask) {
    layer.supports.insert(layer.supports.end(),mask.begin(),mask.end());
  }

  template<class CellType>
  void operator()(std::vector<CellType>& level) const {
    box.layers.emplace_back();
    PackedLayer& layer=box.layers.back();
    layer.rank=level.size();
    if (box.squarefree)
      layer.supports.reserve(layer.rank*((box.owner->N+63)/64));
    else layer.degrees.reserve(layer.rank*box.owner->N);
    size_t nnz=0;
    layer.signedCoefficients=true;
    for (auto& cell:level) {
      nnz+=cell.boundary.size();
      if (layer.signedCoefficients)
        for (auto& term:cell.boundary) {
          const number value=coefficient(term).value;
          if (!n_IsOne(value,field) && !n_IsMOne(value,field)) {
            layer.signedCoefficients=false;
            break;
          }
        }
    }
    layer.rows.reserve(nnz);
    layer.starts.reserve(layer.rank+1);
    if (layer.signedCoefficients) layer.negative.assign((nnz+63)/64,0);
    else layer.values.reserve(nnz);
    layer.starts.push_back(0);
    for (auto& cell:level) {
      appendLabel(layer,label(cell));
      for (auto& term:cell.boundary) {
        Scalar& value=coefficient(term);
        const size_t k=layer.rows.size();
        layer.rows.push_back(row(term));
        if (layer.signedCoefficients) {
          if (!n_IsOne(value.value,field)) layer.negative[k/64]|=uint64_t(1)<<(k%64);
        } else {
          layer.values.push_back(value.value);
          value.field=NULL; // Transfer ownership to the box.
        }
      }
      layer.starts.push_back(layer.rows.size());
    }
    std::vector<CellType>().swap(level);
  }
};

static Box pack(Complex& c,ring r,bool sf,const char* method) {
  std::shared_ptr<PackedComplex> b(new PackedComplex(r,sf,method));
  b->layers.reserve(c.size());
  LayerPacker emit(*b);
  for (auto& level:c) emit(level);
  return b;
}

// If an edge comes before both neighbors on a cycle, no L-admissible
// face can contain both of those neighbors: their lcm covers the earlier
// edge. Alternating the edges gives floor(n/2) such local minima. The
// same divisibility holds after replacing x_i throughout by x_i^a_i.
static std::vector<int> cycleGeneratorOrder(const std::vector<Degree>& generators,
                                            bool& squarefree) {
  const size_t n=generators.size();
  if (n<8 || n>generators[0].size()) return {};
  struct Vertex {
    int first=-1, second=-1;
    long power=0;
  };
  std::vector<Vertex> vertices(generators[0].size());
  std::vector<std::pair<int,int> > edges;
  edges.reserve(n);
  squarefree=true;
  for (size_t e=0;e<n;++e) {
    int a=-1,b=-1;
    for (size_t v=0;v<vertices.size();++v) {
      const long power=generators[e][v];
      if (power==0) continue;
      if (b!=-1) return {};
      if (a==-1) a=static_cast<int>(v);
      else b=static_cast<int>(v);
      Vertex& vertex=vertices[v];
      if (vertex.first==-1) {
        vertex.first=static_cast<int>(e);
        vertex.power=power;
      } else {
        if (vertex.second!=-1 || vertex.power!=power) return {};
        vertex.second=static_cast<int>(e);
      }
      if (power!=1) squarefree=false;
    }
    if (b==-1) return {};
    edges.emplace_back(a,b);
  }
  // Follow the component of edge zero. A missing neighbor or early return
  // rules out paths and disconnected unions of cycles.
  std::vector<int> cycle;
  cycle.reserve(n);
  int edge=0, endpoint=edges[0].second;
  do {
    cycle.push_back(edge);
    const Vertex& v=vertices[endpoint];
    edge=v.first==edge ? v.second : v.first;
    if (edge<0) return {};
    const auto& next=edges[edge];
    endpoint=next.first==endpoint ? next.second : next.first;
  } while (edge!=0);
  if (cycle.size()!=n) return {};
  int minima=0;
  for (size_t i=0;i<n;++i)
    if (cycle[i]<cycle[(i+n-1)%n] && cycle[i]<cycle[(i+1)%n]) ++minima;
  // Improve only the one-minimum ordering, gaining at least three minima.
  if (minima!=1) return {};
  std::vector<int> order;
  order.reserve(n);
  for (size_t i=0;i+1<n;i+=2) order.push_back(cycle[i]);
  for (size_t i=1;i<n;i+=2) order.push_back(cycle[i]);
  if (n%2) order.push_back(cycle.back());
  return order;
}

static Box packedLyubeznikInOrder(const std::vector<Degree>& generators,
                                  const std::vector<squarefree_detail::Support>* supports,
                                  ring r, size_t budget,
                                  const std::vector<int>& order, bool squarefreeCycle) {
  using namespace squarefree_detail;
  std::vector<Support> reorderedSupports;
  std::vector<Degree> reorderedDegrees;
  if (!order.empty()) {
    if (supports || squarefreeCycle) {
      reorderedSupports.reserve(order.size());
      for (int i:order)
        if (supports) reorderedSupports.push_back((*supports)[i]);
        else reorderedSupports.push_back(supportOf(generators[i]));
    } else {
      reorderedDegrees.reserve(order.size());
      for (int i:order) reorderedDegrees.push_back(generators[i]);
    }
  }
  std::shared_ptr<PackedComplex> box(new PackedComplex(r,supports || !reorderedSupports.empty(),
    supports ? "squarefree Lyubeznik bitmasks" : "Lyubeznik"));
  LayerPacker emit(*box);
  if (!reorderedSupports.empty() || supports)
    squarefreeLyubeznik(reorderedSupports.empty()?*supports:reorderedSupports,
                        order,r->N,r->cf,budget,emit);
  else {
    const auto& labels=reorderedDegrees.empty()?generators:reorderedDegrees;
    const size_t faceWords=(generators.size()+63)/64;
    if (generators.size()<=64)
      nativeLyubeznik<Degree,std::uint64_t>(
        labels,order,r->N,faceWords,r->cf,budget,emit);
    else
      nativeLyubeznik<Degree,Support>(
        labels,order,r->N,faceWords,r->cf,budget,emit);
  }
  while (box->layers.size()>1 && box->layers.back().rank==0)
    box->layers.pop_back();
  return box;
}

static Box packedLyubeznik(const std::vector<Degree>& generators,
                           const std::vector<squarefree_detail::Support>* supports,
                           ring r, size_t budget) {
  bool squarefreeCycle=false;
  const auto order=cycleGeneratorOrder(generators,squarefreeCycle);
  if (!order.empty()) {
    try { return packedLyubeznikInOrder(generators,supports,r,budget,order,squarefreeCycle); }
    catch (const LyubeznikBudgetExceeded&) {
      // Fill-in depends on order. Retry the original order at the same budget.
    }
  }
  return packedLyubeznikInOrder(generators,supports,r,budget,{},false);
}

static int linearQuotientVariable(const Degree& source,const Degree& target,int s) {
  // The target exceeds the source precisely at s, and there by one.
  // Those exponents cancel in x_s*source/target.
  int variable=-1;
  for(size_t v=0;v<source.size();++v) {
    if(v==static_cast<size_t>(s) || source[v]==target[v]) continue;
    if(variable>=0 || source[v]-target[v]!=1) return -1;
    variable=static_cast<int>(v);
  }
  return variable;
}

static Box packRegular(const std::vector<Degree>& generators,
                       const regular_detail::Data& data,ring r,bool sf) {
  std::shared_ptr<PackedComplex> b(new PackedComplex(
    r,sf,"regular linear quotients (formula)"));
  b->regular.reset(new RegularFormula());
  RegularFormula& f=*b->regular;
  f.squarefree=sf;
  f.variables=r->N;
  f.generators=generators.size();
  f.entries=data.entries;
  if(sf) {
    f.generatorSupports.assign(f.generators*f.words(),0);
    for(size_t j=0;j<f.generators;++j)
      for(size_t v=0;v<f.variables;++v)
        if(generators[j][v])
          f.generatorSupports[j*f.words()+v/64]|=uint64_t(1)<<(v%64);
  } else {
    f.generatorDegrees.reserve(f.generators*f.variables);
    for(const Degree& d:generators)
      f.generatorDegrees.insert(f.generatorDegrees.end(),d.begin(),d.end());
  }

  f.colonStarts.reserve(f.generators+1);
  f.colonStarts.push_back(0);
  for(size_t j=0;j<f.generators;++j) {
    for(int variable:data.sets[j]) {
      const int g=data.decomposition[j].find(variable)->second;
      f.colonVariables.push_back(variable);
      f.decomposition.push_back(g);
      f.quotientVariables.push_back(linearQuotientVariable(generators[j],generators[g],variable));
    }
    f.colonStarts.push_back(f.colonVariables.size());
  }

  f.combinations.resize(data.maxSet+1);
  for(size_t n=0;n<=data.maxSet;++n) {
    f.combinations[n].assign(n+1,0);
    f.combinations[n][0]=f.combinations[n][n]=1;
    for(size_t k=1;k<n;++k) {
      const size_t left=f.combinations[n-1][k-1];
      const size_t right=f.combinations[n-1][k];
      if(left>std::numeric_limits<size_t>::max()-right)
        throw std::runtime_error("regular quotient subset count exceeds addressable range");
      f.combinations[n][k]=left+right;
    }
  }

  b->layers.resize(data.maxSet+2);
  b->layers[0].rank=1;
  f.offsets.resize(b->layers.size());
  for(size_t p=1;p<b->layers.size();++p) {
    std::vector<size_t>& offset=f.offsets[p];
    offset.reserve(f.generators+1);
    offset.push_back(0);
    for(size_t j=0;j<f.generators;++j) {
      const size_t add=f.choose(f.colonSize(j),p-1);
      if(add>static_cast<size_t>(INT_MAX)-offset.back())
        throw std::runtime_error("regular quotient resolution exceeds index range");
      offset.push_back(offset.back()+add);
    }
    b->layers[p].rank=offset.back();
  }
  return b;
}

static number packedCoefficient(const PackedLayer& l,size_t k,coeffs field) {
  if(!l.signedCoefficients) return n_Copy(l.values[k],field);
  return n_Init(((l.negative[k/64]>>(k%64))&1) ? -1 : 1,field);
}

static std::vector<size_t> unrankLex(const RegularFormula& f,size_t n,size_t k,size_t rank) {
  if(rank>=f.choose(n,k)) throw std::runtime_error("invalid regular quotient subset rank");
  std::vector<size_t> positions;
  positions.reserve(k);
  size_t candidate=0;
  for(size_t i=0;i<k;++i) {
    for(;;++candidate) {
      const size_t block=f.choose(n-candidate-1,k-i-1);
      if(rank<block) { positions.push_back(candidate++); break; }
      rank-=block;
    }
  }
  return positions;
}

struct FormulaTerm {
  size_t row;
  int sign;
  int removedVariable;
  int factorVariable;
  size_t sourceGenerator;
  size_t targetGenerator;
  bool augmentation;
};

static size_t rankLexSkipping(const RegularFormula& f,size_t n,const size_t* positions,size_t count,
                              size_t skipped) {
  const size_t k=count-1;
  size_t rank=0,start=0,out=0;
  for(size_t i=0;i<count;++i) if(i!=skipped) {
    const size_t p=positions[i];
    rank+=f.choose(n-start,k-out)-f.choose(n-p,k-out);
    start=p+1;
    ++out;
  }
  return rank;
}

static bool targetFacetRank(const RegularFormula& f,size_t source,size_t target,
                            const size_t* sigma,size_t count,size_t skipped,
                            size_t& rank) {
  const size_t k=count-1,n=f.colonSize(target);
  size_t search=0,start=0,out=0;
  rank=0;
  for(size_t i=0;i<count;++i) if(i!=skipped) {
    const int variable=f.colonVariables[f.colonStarts[source]+sigma[i]];
    while(search<n && f.colonVariables[f.colonStarts[target]+search]<variable)
      ++search;
    if(search==n || f.colonVariables[f.colonStarts[target]+search]!=variable)
      return false;
    rank+=f.choose(n-start,k-out)-f.choose(n-search,k-out);
    start=++search;
    ++out;
  }
  return true;
}

template<class Emit>
static void regularBoundaryKnown(const RegularFormula& f,size_t p,size_t j,
                                 const size_t* sigma,size_t sigmaSize,Emit emit) {
  if(p==1) {
    emit(FormulaTerm{0,1,-1,-1,j,j,true});
    return;
  }
  const size_t k=p-1,n=f.colonSize(j);
  for(size_t h=0;h<k;++h) {
    const size_t aligned=f.colonStarts[j]+sigma[h];
    const int removed=f.colonVariables[aligned];
    const int sign=(h&1) ? -1 : 1;
    emit(FormulaTerm{f.offsets[p-1][j]+rankLexSkipping(f,n,sigma,sigmaSize,h),
                     sign,removed,removed,j,j,false});

    const size_t g=static_cast<size_t>(f.decomposition[aligned]);
    size_t targetRank=0;
    if(targetFacetRank(f,j,g,sigma,sigmaSize,h,targetRank))
      emit(FormulaTerm{f.offsets[p-1][g]+targetRank,
                       -sign,removed,f.quotientVariables[aligned],j,g,false});
  }
}

template<class Emit>
static void regularBoundary(const RegularFormula& f,size_t p,size_t column,Emit emit) {
  const std::pair<size_t,size_t> owner=f.ownerAndLocal(p,column);
  const std::vector<size_t> sigma=unrankLex(f,f.colonSize(owner.first),p-1,owner.second);
  regularBoundaryKnown(f,p,owner.first,sigma.data(),sigma.size(),emit);
}

template<class Emit>
static void regularCells(const RegularFormula& f,size_t p,Emit emit) {
  if(p==0 || p>=f.offsets.size()) return;
  const size_t k=p-1;
  if(k>=sizeof(size_t)*CHAR_BIT)
    throw std::runtime_error("regular quotient subset exceeds addressable cell budget");
  size_t sinceInterruptCheck=0;
  for(size_t j=0;j<f.generators;++j) {
    const size_t n=f.colonSize(j);
    if(k>n) continue;
    size_t sigma[sizeof(size_t)*CHAR_BIT];
    for(size_t h=0;h<k;++h) sigma[h]=h;
    bool more=true;
    while(more) {
      if((sinceInterruptCheck++&4095)==0 && siCntrlc)
        throw std::runtime_error("resolution computation interrupted");
      emit(j,sigma,k);
      if(k==0) more=false;
      else {
        size_t h=k;
        while(h>0 && sigma[h-1]==n-k+h-1) --h;
        if(h==0) more=false;
        else {
          ++sigma[h-1];
          for(size_t q=h;q<k;++q) sigma[q]=sigma[q-1]+1;
        }
      }
    }
  }
}

// A ring may admit 63-bit exponents in several variables.  Keep a two-word
// sum so that degree ordering (and hence minimal-generator pruning) cannot
// overflow even when the total degree exceeds a machine word.
static std::pair<unsigned long long,unsigned long long> totalDegree(const Degree& d) {
  unsigned long long high=0,low=0;
  for(long e:d) {
    const unsigned long long previous=low;
    low+=static_cast<unsigned long long>(e);
    if(low<previous) ++high;
  }
  return std::make_pair(high,low);
}
static std::vector<Degree> readGenerators(ideal I,bool sf) {
  if(currRing==NULL || currRing->qideal!=NULL || rIsNCRing(currRing)
     || !rHasGlobalOrdering(currRing) || nCoeff_is_Ring(currRing->cf)
     || rField_is_numeric(currRing))
    throw std::runtime_error("expected a commutative polynomial ring over an exact field with global ordering");
  struct Generator {
    std::pair<unsigned long long,unsigned long long> total;
    Degree exponents;
  };
  std::vector<Generator> input;
  for(int j=0;j<IDELEMS(I);++j) {
    poly p=I->m[j]; if(p==NULL) continue;
    if(pNext(p)!=NULL || p_GetComp(p,currRing)!=0)
      throw std::runtime_error("expected a monomial ideal");
    Degree d(currRing->N);
    for(int v=0;v<currRing->N;++v) {
      d[v]=p_GetExp(p,v+1,currRing);
      if(sf && d[v]>1) throw std::runtime_error("squarefreeResolution requires squarefree monomial generators");
    }
    input.push_back(Generator{totalDegree(d),std::move(d)});
  }
  // Deterministic degree/lex order makes divisibility pruning independent of the
  // user's generator order and places likely rooting generators first.
  std::sort(input.begin(),input.end(),[](const Generator& a,const Generator& b) {
    return a.total!=b.total ? a.total<b.total : a.exponents>b.exponents;
  });
  input.erase(std::unique(input.begin(),input.end(),[](const Generator& a,const Generator& b) {
    return a.exponents==b.exponents;
  }),input.end());
  std::vector<Degree> minimal;
  size_t smallerCount=0;
  for(size_t j=0;j<input.size();++j) {
    if(j==0 || input[j].total!=input[j-1].total) smallerCount=minimal.size();
    // Distinct monomials of equal total degree cannot divide one another.
    const Degree& d=input[j].exponents;
    if (std::none_of(minimal.begin(),minimal.begin()+smallerCount,
                     [&](const Degree& a) { return divides(a,d); }))
      minimal.push_back(std::move(input[j].exponents));
  }
  return minimal;
}

static Box build(leftv args,bool sf) {
  if(!args || args->Typ()!=IDEAL_CMD)
    throw std::runtime_error("expected an ideal and an optional positive integer budget");
  size_t budget=200000;
  if(args->next) {
    leftv v=args->next;
    if(v->Typ()!=INT_CMD || v->next || (long)v->Data()<=0)
      throw std::runtime_error("construction budget must be a positive integer");
    budget=(size_t)(long)v->Data();
  }
  auto gens=readGenerators((ideal)args->Data(),sf);
  Complex c;
  if(gens.empty()) {
    c.resize(1); c[0].push_back(Cell{Degree(currRing->N,0),Column()});
    return pack(c,currRing,sf,sf?"support lattice":"Lyubeznik");
  }
  regular_detail::Data regular;
  if(regularQuotientData(gens,budget,regular))
    return packRegular(gens,regular,currRing,sf);
  if(!sf) return packedLyubeznik(gens,NULL,currRing,budget);

  using namespace squarefree_detail;
  std::vector<Support> supports;
  supports.reserve(gens.size());
  for (const Degree& generator:gens) supports.push_back(supportOf(generator));
  if (gens.size()>1 && preferLyubeznik(supports)) {
    try { return packedLyubeznik(gens,&supports,currRing,budget); }
    catch (const LyubeznikBudgetExceeded&) {
      // Discard the partial box and try the support lattice within the budget.
    }
  }
  c=supportResolution(gens,supports,currRing->cf,budget);
  return pack(c,currRing,true,"support lattice");
}
static const PackedComplex& getBox(leftv a) {
  if(!a || a->Typ()!=boxType || a->Data()==NULL || !*(Box*)a->Data())
    throw std::runtime_error("expected an initialized monresbox");
  const PackedComplex& b=**(Box*)a->Data();
  if(currRing!=b.owner) throw std::runtime_error("monresbox belongs to a different basering");
  return b;
}
static size_t getLevel(leftv a,size_t last,bool allowZero=false) {
  if(!a || a->Typ()!=INT_CMD || (long)a->Data()<(allowZero?0:1)
     || (size_t)(long)a->Data()>last)
    throw std::runtime_error("homological degree outside the monresbox");
  return (size_t)(long)a->Data();
}
static void setSupportWord(poly result,size_t word,uint64_t bits,ring r) {
  size_t bit;
  while(squarefree_detail::NativeMaskOps<uint64_t>::popFirst(bits,bit))
    p_SetExp(result,word*64+bit+1,1,r);
}

static poly formulaEntry(const PackedComplex& b,const FormulaTerm& term,
                         bool vectorEntry) {
  const RegularFormula& f=*b.regular;
  poly result=p_NSet(n_Init(term.sign,b.owner->cf),b.owner);
  if(term.factorVariable>=0) {
    p_SetExp(result,term.factorVariable+1,1,b.owner);
  } else if(f.squarefree) {
    const size_t words=f.words();
    for(size_t w=0;w<words;++w) {
      uint64_t bits=0;
      if(term.augmentation)
        bits=f.generatorSupports[term.sourceGenerator*words+w];
      else {
        bits=f.generatorSupports[term.sourceGenerator*words+w];
        if(static_cast<size_t>(term.removedVariable/64)==w)
          bits|=uint64_t(1)<<(term.removedVariable%64);
        bits&=~f.generatorSupports[term.targetGenerator*words+w];
      }
      setSupportWord(result,w,bits,b.owner);
    }
  } else {
    for(size_t v=0;v<f.variables;++v) {
      long exponent=0;
      if(term.augmentation) exponent=f.generatorExponent(term.sourceGenerator,v);
      else {
        const long source=f.generatorExponent(term.sourceGenerator,v);
        const long target=f.generatorExponent(term.targetGenerator,v);
        if(v==static_cast<size_t>(term.removedVariable)
           && source==std::numeric_limits<long>::max())
          throw std::runtime_error("exponent overflow in regular quotient differential");
        exponent=source+(v==static_cast<size_t>(term.removedVariable))-target;
        if(exponent<0) throw std::runtime_error("invalid regular quotient differential degree");
      }
      if(exponent) p_SetExp(result,v+1,exponent,b.owner);
    }
  }
  if(vectorEntry) p_SetComp(result,term.row+1,b.owner);
  p_Setm(result,b.owner);
  return result;
}

static poly entry(const PackedComplex& b,size_t p,size_t col,size_t k,bool vectorEntry) {
  const PackedLayer& l=b.layers[p];
  const int row=l.rows[k];
  poly t=p_NSet(packedCoefficient(l,k,b.owner->cf),b.owner);
  if(b.squarefree) {
    const size_t words=(static_cast<size_t>(b.owner->N)+63)/64;
    for(size_t w=0;w<words;++w) {
      const uint64_t bits=l.supports[col*words+w] & ~b.layers[p-1].supports[row*words+w];
      setSupportWord(t,w,bits,b.owner);
    }
  } else {
    for(int v=0;v<b.owner->N;++v)
      p_SetExp(t,v+1,b.exponent(p,col,v)-b.exponent(p-1,row,v),b.owner);
  }
  if(vectorEntry) p_SetComp(t,row+1,b.owner);
  p_Setm(t,b.owner); return t;
}
static ideal expandLayer(const PackedComplex& b,size_t p,bool firstIdeal) {
  const PackedLayer& l=b.layers[p];
  auto cleanup=[&b](ideal layer) { id_Delete(&layer,b.owner); };
  std::unique_ptr<sip_sideal,decltype(cleanup)> out(
    idInit(std::max(size_t(1),l.rank),b.layers[p-1].rank),cleanup);
  if(b.regular) {
    size_t column=0;
    regularCells(*b.regular,p,[&](size_t j,const size_t* sigma,size_t sigmaSize) {
      regularBoundaryKnown(*b.regular,p,j,sigma,sigmaSize,[&](const FormulaTerm& term) {
        out->m[column]=p_Add_q(out->m[column],formulaEntry(b,term,!firstIdeal),b.owner);
      });
      ++column;
    });
    if(column!=l.rank) throw std::runtime_error("regular quotient formula rank mismatch");
  } else {
    for(size_t j=0;j<l.rank;++j) {
      if((j&4095)==0 && siCntrlc) throw std::runtime_error("resolution computation interrupted");
      for(size_t k=l.starts[j];k<l.starts[j+1];++k)
        out->m[j]=p_Add_q(out->m[j],entry(b,p,j,k,!firstIdeal),b.owner);
    }
  }
  return out.release();
}
static size_t displayedLength(const PackedComplex& b) {
  return std::max(size_t(2),b.layers.size());
}
static syStrategy explicitResolution(const PackedComplex& b) {
  const size_t maps=b.layers.size()-1;
  if (maps >= SHRT_MAX) throw std::runtime_error("resolution exceeds Singular length representation");
  syStrategy result=(syStrategy)omAlloc0(sizeof(ssyStrategy));
  result->length=displayedLength(b);
  result->list_length=result->length;
  result->minres=(resolvente)omAlloc0((result->length+1)*sizeof(ideal));
  try {
    if(maps==0) result->minres[0]=idInit(1,1);
    else for(size_t p=1;p<=maps;++p) {
      if(siCntrlc) throw std::runtime_error("resolution computation interrupted");
      result->minres[p-1]=expandLayer(b,p,p==1);
    }
    result->minres[result->length-1]=idInit(1,b.layers.back().rank);
  } catch(...) {
    syKillComputation(result,b.owner);
    throw;
  }
  return result;
}
static BOOLEAN report(const std::exception& e) { Werror("%s",e.what()); return TRUE; }
static BOOLEAN compute(leftv res,leftv args,bool sf,bool boxed) {
  try {
    Box b=build(args,sf);
    if(boxed) { res->data=new Box(std::move(b)); res->rtyp=boxType; }
    else { res->data=explicitResolution(*b); res->rtyp=RESOLUTION_CMD; }
    return FALSE;
  } catch(const std::exception& e) { return report(e); }
}
static BOOLEAN generalExplicit(leftv r,leftv a) { return compute(r,a,false,false); }
static BOOLEAN squarefreeExplicit(leftv r,leftv a) { return compute(r,a,true,false); }
static BOOLEAN generalBox(leftv r,leftv a) { return compute(r,a,false,true); }
static BOOLEAN squarefreeBox(leftv r,leftv a) { return compute(r,a,true,true); }
// syStrategy already stores sparse polynomial columns. Its first map is an
// ideal, whereas an smatrix represents each column as a module vector.
struct SparseResolution {
  syStrategy strategy;
  ring owner;
  explicit SparseResolution(const PackedComplex& b)
    : strategy(explicitResolution(b)), owner(rIncRefCnt(b.owner)) {}
  ~SparseResolution() { syKillComputation(strategy,owner); rKill(owner); }
  SparseResolution(const SparseResolution&)=delete;
  SparseResolution& operator=(const SparseResolution&)=delete;

  int size() const { return sySize(strategy); }

  ideal copyMap(int p) const {
    // liMakeResolv presents the syzygies of a zero generating set as a free module.
    if(p>1 && idIs0(strategy->minres[p-2]))
      return id_FreeModule(IDELEMS(strategy->minres[p-2]),owner);
    ideal m=id_Copy(strategy->minres[p-1],owner);
    if(p==1)
      for(int j=0;j<IDELEMS(m);++j) p_SetCompP(m->m[j],1,owner);
    return m;
  }
  void nativeResolution(leftv out) const {
    out->data=syCopy(strategy);
    out->rtyp=RESOLUTION_CMD;
  }
};
using SparseHandle=std::shared_ptr<const SparseResolution>;
static int sparseType=0;

static BOOLEAN boxOp1(int op,leftv res,leftv a) {
  if(op!=sparseType && op!=RESOLUTION_CMD) {
    const BOOLEAN failed=blackboxDefaultOp1(op,res,a);
    if(!failed) a->CleanUp();
    return failed;
  }
  try {
    const PackedComplex& b=getBox(a);
    if(a->next) throw std::runtime_error("expected one monresbox");
    if(op==sparseType) res->data=new SparseHandle(std::make_shared<SparseResolution>(b));
    else res->data=explicitResolution(b);
    res->rtyp=op;
    a->CleanUp();
    return FALSE;
  } catch(const std::exception& e) { a->CleanUp(); return report(e); }
}

static BOOLEAN convertResolution(leftv res,leftv args,int target,const char* command) {
  if(!args || args->next) {
    Werror("%s expects one argument",command);
    return TRUE;
  }
  const int type=args->Typ();
  blackbox* source=getBlackboxStuff(type);
  if(source && source->blackbox_Op1!=blackboxDefaultOp1) {
    // Unary callbacks may consume their operand; C procedures borrow theirs.
    sleftv operand;
    operand.Copy(args);
    const BOOLEAN failed=errorreported || source->blackbox_Op1(target,res,&operand);
    operand.CleanUp();
    if(!failed && !errorreported && res->Typ()==target) return FALSE;
    res->CleanUp();
    if(errorreported) return TRUE;
  }
  Werror("%s does not support type %s",command,Tok2Cmdname(type));
  return TRUE;
}
static BOOLEAN sparseResolution(leftv r,leftv a) { return convertResolution(r,a,sparseType,"sparseResolution"); }
static BOOLEAN denseResolution(leftv r,leftv a) { return convertResolution(r,a,RESOLUTION_CMD,"denseResolution"); }

static void* sparseInit(blackbox*) { return new SparseHandle(); }
static void sparseDestroy(blackbox*,void* d) { delete static_cast<SparseHandle*>(d); }
static void* sparseCopy(blackbox*,void* d) {
  return d ? new SparseHandle(*static_cast<SparseHandle*>(d)) : new SparseHandle();
}
static BOOLEAN sparseAssign(leftv target,leftv source) {
  if(source->Typ()!=sparseType) {
    WerrorS("expected a sparseresolution");
    return TRUE;
  }
  void* replacement=sparseCopy(NULL,source->Data());
  sparseDestroy(NULL,target->Data());
  if(target->rtyp==IDHDL) IDDATA((idhdl)target->data)=static_cast<char*>(replacement);
  else target->data=replacement;
  source->CleanUp();
  return FALSE;
}
static char* sparseString(blackbox*,void* d) {
  const SparseHandle* h=static_cast<const SparseHandle*>(d);
  if(!h || !*h) return omStrDup("uninitialized sparseresolution");
  std::ostringstream s;
  s<<"sparseresolution of size "<<(*h)->size();
  return omStrDup(s.str().c_str());
}

static const SparseResolution& sparseValue(leftv arg,bool needsRing) {
  const SparseHandle* h=static_cast<const SparseHandle*>(arg->Data());
  if(!h || !*h) throw std::runtime_error("expected an initialized sparseresolution");
  if(needsRing && (*h)->owner!=currRing)
    throw std::runtime_error("sparseresolution belongs to a different basering");
  return **h;
}
static BOOLEAN sparseOp1(int op,leftv res,leftv arg) {
  if(op!=COUNT_CMD && op!=RESOLUTION_CMD && op!=BETTI_CMD) {
    const BOOLEAN failed=blackboxDefaultOp1(op,res,arg);
    if(!failed) arg->CleanUp();
    return failed;
  }
  try {
    const SparseResolution& d=sparseValue(arg,op!=COUNT_CMD);
    if(op==COUNT_CMD) {
      res->data=(void*)(long)d.size();
      res->rtyp=INT_CMD;
    } else if(op==RESOLUTION_CMD) {
      d.nativeResolution(res);
    } else {
      sleftv native;
      native.Init();
      d.nativeResolution(&native);
      arg->CleanUp();
      return iiExprArith1(res,&native,BETTI_CMD);
    }
    arg->CleanUp();
    return FALSE;
  } catch(const std::exception& e) { arg->CleanUp(); return report(e); }
}
static BOOLEAN sparseOp2(int op,leftv res,leftv arg,leftv index) {
  if((op!='[' && op!=BETTI_CMD) || arg->Typ()!=sparseType)
    return blackboxDefaultOp2(op,res,arg,index);
  try {
    const SparseResolution& d=sparseValue(arg,true);
    if(op==BETTI_CMD) {
      sleftv native;
      native.Init();
      d.nativeResolution(&native);
      arg->CleanUp();
      return iiExprArith2(res,&native,BETTI_CMD,index);
    }
    if(index->Typ()!=INT_CMD) throw std::runtime_error("expected an integer differential index");
    const long p=(long)index->Data();
    if(p<1 || p>d.size()) throw std::runtime_error("sparse differential index out of range");
    res->data=d.copyMap(static_cast<int>(p));
    res->rtyp=SMATRIX_CMD;
    arg->CleanUp();
    index->CleanUp();
    return FALSE;
  } catch(const std::exception& e) { arg->CleanUp(); index->CleanUp(); return report(e); }
}
static BOOLEAN sparseOpM(int op,leftv res,leftv arg) {
  if(op!=LIST_CMD || arg->next!=NULL) {
    const BOOLEAN failed=blackboxDefaultOpM(op,res,arg);
    if(!failed && op==STRING_CMD) arg->CleanUp();
    return failed;
  }
  try {
    const SparseResolution& d=sparseValue(arg,true);
    auto cleanup=[&d](lists l) { l->Clean(d.owner); };
    std::unique_ptr<slists,decltype(cleanup)> maps((lists)omAllocBin(slists_bin),cleanup);
    const int count=d.size();
    maps->Init(count);
    for(int p=1;p<=count;++p) {
      if(siCntrlc) throw std::runtime_error("resolution computation interrupted");
      maps->m[p-1].data=d.copyMap(p);
      maps->m[p-1].rtyp=SMATRIX_CMD;
    }
    res->data=maps.release();
    res->rtyp=LIST_CMD;
    arg->CleanUp();
    return FALSE;
  } catch(const std::exception& e) { arg->CleanUp(); return report(e); }
}
static BOOLEAN boxRanks(leftv res,leftv a) {
  try { const auto& b=getBox(a); if(a->next) throw std::runtime_error("expected one monresbox");
    intvec* ranks=new intvec(b.layers.size());
    for(size_t p=0;p<b.layers.size();++p) (*ranks)[p]=b.layers[p].rank;
    res->data=ranks; res->rtyp=INTVEC_CMD; return FALSE;
  } catch(const std::exception& e) { return report(e); }
}
static BOOLEAN boxDegrees(leftv res,leftv a) {
  try { const auto& b=getBox(a); const size_t p=getLevel(a->next,b.layers.size()-1,true);
    if(a->next->next) throw std::runtime_error("expected a monresbox and a homological degree");
    if (b.owner->N!=0 && b.layers[p].rank > static_cast<size_t>(INT_MAX / b.owner->N))
      throw std::runtime_error("degree matrix dimensions exceed intmat capacity");
    intvec* d=new intvec(b.owner->N,b.layers[p].rank,0);
    if(b.regular && p!=0) {
      const RegularFormula& f=*b.regular;
      size_t column=0;
      try {
        regularCells(f,p,[&](size_t owner,const size_t* sigma,size_t sigmaSize) {
          for(int variable=0;variable<b.owner->N;++variable) {
            const long exponent=f.generatorExponent(owner,variable);
            if(exponent>INT_MAX) throw std::runtime_error(
              "multidegree exponent exceeds intmat capacity");
            (*d)[variable*b.layers[p].rank+column]=exponent;
          }
          for(size_t h=0;h<sigmaSize;++h) {
            const int variable=f.colonVariables[f.colonStarts[owner]+sigma[h]];
            const size_t index=variable*b.layers[p].rank+column;
            const int exponent=(*d)[index];
            if(exponent==INT_MAX) throw std::runtime_error(
              "multidegree exponent exceeds intmat capacity");
            (*d)[index]=exponent+1;
          }
          ++column;
        });
      } catch(...) {
        delete d;
        throw;
      }
      if(column!=b.layers[p].rank) { delete d; throw std::runtime_error(
        "regular quotient formula rank mismatch"); }
    } else {
      for(int v=0;v<b.owner->N;++v) for(size_t j=0;j<b.layers[p].rank;++j) {
        const long exponent=b.exponent(p,j,v);
        if(exponent>INT_MAX) { delete d; throw std::runtime_error(
          "multidegree exponent exceeds intmat capacity"); }
        (*d)[v*b.layers[p].rank+j]=exponent;
      }
    }
    res->data=d; res->rtyp=INTMAT_CMD; return FALSE;
  } catch(const std::exception& e) { return report(e); }
}
static BOOLEAN boxDifferential(leftv res,leftv a,bool sparse) {
  try {
    const auto& b=getBox(a);
    const size_t p=getLevel(a->next,displayedLength(b));
    if(a->next->next) throw std::runtime_error("expected a monresbox and a homological degree");
    ideal layer;
    if(p<b.layers.size()) {
      if(!sparse && b.layers[p-1].rank && b.layers[p].rank>static_cast<size_t>(INT_MAX)/b.layers[p-1].rank)
        throw std::runtime_error("differential exceeds matrix capacity; use monresSparseMatrix or monresApply");
      layer=expandLayer(b,p,false);
    } else if(b.layers.size()==1 && p==2) {
      // Singular displays the syzygy of the zero generator as a free module.
      layer=id_FreeModule(1,b.owner);
    } else {
      layer=idInit(1,b.layers.back().rank);
    }
    if(sparse) { res->data=layer; res->rtyp=SMATRIX_CMD; }
    else { res->data=id_Module2Matrix(layer,b.owner); res->rtyp=MATRIX_CMD; }
    return FALSE;
  } catch(const std::exception& e) { return report(e); }
}
static BOOLEAN boxMatrix(leftv r,leftv a) { return boxDifferential(r,a,false); }
static BOOLEAN boxSparseMatrix(leftv r,leftv a) { return boxDifferential(r,a,true); }
static BOOLEAN boxApply(leftv res,leftv a) {
  try { const auto& b=getBox(a); const size_t p=getLevel(a->next,b.layers.size()-1);
    leftv v=a->next->next;
    if(!v || v->Typ()!=VECTOR_CMD || v->next)
      throw std::runtime_error("expected a monresbox, a homological degree, and a vector");
    const PackedLayer& l=b.layers[p]; poly input=(poly)v->Data();
    for(poly t=input;t;t=pNext(t))
      if(p_GetComp(t,b.owner)<1 || p_GetComp(t,b.owner)>l.rank)
        throw std::runtime_error("vector component exceeds the differential source rank");
    poly out=NULL;
    for(poly t=input;t;t=pNext(t)) {
      const size_t col=p_GetComp(t,b.owner)-1;
      if(b.regular) {
        regularBoundary(*b.regular,p,col,[&](const FormulaTerm& term) {
          poly m=p_Head(t,b.owner); p_SetComp(m,0,b.owner); p_Setm(m,b.owner);
          poly e=formulaEntry(b,term,true);
          if(!p_LmExpVectorAddIsOk(m,e,b.owner)) {
            p_Delete(&m,b.owner); p_Delete(&e,b.owner); p_Delete(&out,b.owner);
            throw std::runtime_error("monresApply exponent overflow; use a ring with a larger exponent bound");
          }
          out=p_Add_q(out,p_Mult_q(m,e,b.owner),b.owner);
        });
      } else for(size_t k=l.starts[col];k<l.starts[col+1];++k) {
        poly m=p_Head(t,b.owner); p_SetComp(m,0,b.owner); p_Setm(m,b.owner);
        poly e=entry(b,p,col,k,true);
        if(!p_LmExpVectorAddIsOk(m,e,b.owner)) {
          p_Delete(&m,b.owner); p_Delete(&e,b.owner); p_Delete(&out,b.owner);
          throw std::runtime_error("monresApply exponent overflow; use a ring with a larger exponent bound");
        }
        out=p_Add_q(out,p_Mult_q(m,e,b.owner),b.owner);
      }
    }
    res->data=out; res->rtyp=VECTOR_CMD; return FALSE;
  } catch(const std::exception& e) { return report(e); }
}
static void boxDestroy(blackbox*,void* d) { delete (Box*)d; }
static void* boxInit(blackbox*) { return new Box(); }
static void* boxCopy(blackbox*,void* d) { return d?new Box(*(Box*)d):new Box(); }
static char* boxString(blackbox*,void* d) {
  if(!d || !*(Box*)d) return omStrDup("uninitialized monresbox");
  const auto& b=**(Box*)d; std::ostringstream s;
  s<<"monresbox ("<<b.method<<"), ranks:";
  for(const auto& l:b.layers) s<<" "<<l.rank;
  s<<", "<<b.entries()<<" nonzero entries, "<<b.payloadBytes()<<" packed bytes";
  return omStrDup(s.str().c_str());
}
static BOOLEAN boxAssign(leftv l,leftv r) {
  if(r->Typ()!=boxType) { WerrorS("expected a monresbox"); return TRUE; }
  Box* copy=(Box*)boxCopy(NULL,r->Data()); delete (Box*)l->Data();
  if(l->rtyp==IDHDL) IDDATA((idhdl)l->data)=(char*)copy; else l->data=copy;
  r->CleanUp();
  return FALSE;
}
} // anonymous namespace
} // namespace monres

void iiInitMonres() {
  using namespace monres;
  if(boxType!=0) return;
  blackbox* bb=(blackbox*)omAlloc0(sizeof(blackbox));
  bb->blackbox_destroy=boxDestroy; bb->blackbox_Init=boxInit;
  bb->blackbox_Copy=boxCopy; bb->blackbox_Assign=boxAssign;
  bb->blackbox_String=boxString;
  bb->blackbox_Op1=boxOp1;
  boxType=setBlackboxStuff(bb,"monresbox");
  blackbox* sparse=(blackbox*)omAlloc0(sizeof(blackbox));
  sparse->blackbox_Init=sparseInit;
  sparse->blackbox_destroy=sparseDestroy;
  sparse->blackbox_Copy=sparseCopy;
  sparse->blackbox_Assign=sparseAssign;
  sparse->blackbox_String=sparseString;
  sparse->blackbox_Op1=sparseOp1;
  sparse->blackbox_Op2=sparseOp2;
  sparse->blackbox_OpM=sparseOpM;
  sparseType=setBlackboxStuff(sparse,"sparseresolution");
  iiAddCproc("kernel","monomialResolution",FALSE,generalExplicit);
  iiAddCproc("kernel","squarefreeResolution",FALSE,squarefreeExplicit);
  iiAddCproc("kernel","monomialResolutionBox",FALSE,generalBox);
  iiAddCproc("kernel","squarefreeResolutionBox",FALSE,squarefreeBox);
  iiAddCproc("kernel","sparseResolution",FALSE,sparseResolution);
  iiAddCproc("kernel","denseResolution",FALSE,denseResolution);
  iiAddCproc("kernel","monresRanks",FALSE,boxRanks);
  iiAddCproc("kernel","monresDegrees",FALSE,boxDegrees);
  iiAddCproc("kernel","monresMatrix",FALSE,boxMatrix);
  iiAddCproc("kernel","monresSparseMatrix",FALSE,boxSparseMatrix);
  iiAddCproc("kernel","monresApply",FALSE,boxApply);
}

// Allows testing this exact translation unit against an installed libSingular;
// the normal build registers it directly through iiInitExtraCprocs().
#ifdef MONRES_STANDALONE_TEST
extern "C" int mod_init(SModulFunctions*) {
  package saved=currPack; currPack=basePack; iiInitMonres(); currPack=saved;
  return MAX_TOK;
}
#endif

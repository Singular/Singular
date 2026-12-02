LIB "tst.lib";
tst_init();

proc mrAssert(int condition, string message)
{
  if (!condition) { ERROR("MONRES_CHECK_FAILED: " + message); }
}

proc mrSameBetti(intmat actual, intmat expected, string label)
{
  mrAssert(nrows(actual)==nrows(expected), label+": Betti row count");
  mrAssert(ncols(actual)==ncols(expected), label+": Betti column count");
  mrAssert(actual==expected, label+": graded Betti table");
}

proc mrCheckComplex(ideal inputIdeal, resolution candidate, string label)
{
  list differentials=list(candidate);
  mrAssert(size(differentials)>0,label+": missing first differential");
  module previous=differentials[1];
  module inputModule=inputIdeal;
  mrAssert(size(reduce(previous,std(inputModule)))==0,label+": image contained in ideal");
  mrAssert(size(reduce(inputModule,std(previous)))==0,label+": ideal contained in image");
  int unitIdeal=(reduce(ideal(1),std(inputIdeal))==0);
  int stage; int rowIndex; int columnIndex;
  matrix differential=matrix(previous,1,max(1,size(previous)));
  if (!unitIdeal)
  {
    for (columnIndex=1;columnIndex<=ncols(differential);columnIndex++)
    {
      mrAssert(jet(differential[1,columnIndex],0)==0,label+": minimal first differential");
    }
  }
  if (size(previous)==0)
  {
    // Singular may materialize a formal 0 <- R <- R tail for the zero
    // ideal. Its minimal Betti table is checked by the caller; no nonzero
    // image exists here, and the compact representation must have rank [1].
    return(1);
  }
  module kernelModule;
  module current;
  matrix nextDifferential;
  for (stage=2;stage<=size(differentials);stage++)
  {
    current=differentials[stage];
    kernelModule=syz(previous);
    mrAssert(size(reduce(current,std(kernelModule)))==0,label+": image contained in kernel at "+string(stage));
    mrAssert(size(reduce(kernelModule,std(current)))==0,label+": kernel contained in image at "+string(stage));
    if (size(current)==0)
    {
      for (stage=stage+1;stage<=size(differentials);stage++)
      {
        mrAssert(size(differentials[stage])==0,label+": nonzero tail after zero");
      }
      return(1);
    }
    nextDifferential=matrix(current,size(previous),size(current));
    mrAssert(size(ideal(differential*nextDifferential))==0,label+": differential product at "+string(stage));
    for (rowIndex=1;rowIndex<=nrows(nextDifferential);rowIndex++)
    {
      for (columnIndex=1;columnIndex<=ncols(nextDifferential);columnIndex++)
      {
        mrAssert(jet(nextDifferential[rowIndex,columnIndex],0)==0,label+": nonminimal entry at "+string(stage));
      }
    }
    previous=current;
    differential=nextDifferential;
  }
  mrAssert(size(syz(previous))==0,label+": last differential is not injective");
  return(1);
}

proc mrCheckBox(ideal inputIdeal, def compact, string label)
{
  intvec ranks=monresRanks(compact);
  mrAssert(ranks[1]==1,label+": rank of F0");
  if (size(inputIdeal)==0) { mrAssert(size(ranks)==1,label+": zero ideal ranks"); }
  mrAssert(typeof(compact)=="monresbox",label+": compact resolution type");
  sparseresolution sparseMaps=sparseResolution(compact);
  mrAssert(typeof(sparseMaps)=="sparseresolution",label+": sparse resolution type");
  def explicitResolution=denseResolution(compact);
  def denseFromSparse=denseResolution(sparseMaps);
  mrAssert(typeof(explicitResolution)=="resolution" && typeof(denseFromSparse)=="resolution",
           label+": dense conversion type");
  list sparseList=list(sparseMaps);
  mrAssert(size(sparseList)==size(sparseMaps),label+": sparse list length");
  resolution converted=resolution(sparseMaps);
  mrAssert(size(sparseMaps)==size(converted),label+": sparse resolution length");
  list nativeMaps=list(explicitResolution);
  list convertedMaps=list(denseFromSparse);
  mrAssert(size(convertedMaps)==size(nativeMaps),label+": dense conversion length");
  mrAssert(size(sparseList)==size(nativeMaps),label+": native list length");
  matrix nativeMap;
  for (int p=1;p<=size(nativeMaps);p++)
  {
    nativeMap=matrix(nativeMaps[p]);
    def directSparse=monresSparseMatrix(compact,p);
    def directDense=monresMatrix(compact,p);
    mrAssert(typeof(directSparse)=="smatrix" && typeof(directDense)=="matrix",
             label+": direct differential types");
    mrAssert(directSparse==sparseList[p] && directDense==nativeMap,
             label+": direct differential dimensions and entries");
    kill directSparse,directDense;
    mrAssert(matrix(convertedMaps[p])==nativeMap,label+": dense conversion entries");
    mrAssert(typeof(sparseList[p])=="smatrix" && typeof(sparseMaps[p])=="smatrix",
             label+": sparse differential type");
    mrAssert(nrows(sparseList[p])==nrows(nativeMap) && ncols(sparseList[p])==ncols(nativeMap),
             label+": displayed differential dimensions");
    mrAssert(sparseList[p]==sparseMaps[p] && matrix(sparseList[p])==nativeMap,
             label+": displayed differential entries");
  }
  if (size(inputIdeal)==0)
  {
    mrAssert(size(sparseList)==2 && sparseList[1][1,1]==0 && sparseList[2][1,1]==1,
             label+": zero ideal displayed tail");
  }
  mrSameBetti(betti(converted),betti(explicitResolution),label+": sparse resolution conversion");
  mrSameBetti(betti(denseFromSparse),betti(explicitResolution),label+": dense conversion Betti");
  kill converted;
  mrSameBetti(betti(sparseMaps),betti(explicitResolution),label+": sparse Betti");
  mrSameBetti(betti(sparseMaps,0),betti(explicitResolution,0),label+": sparse Betti with option");
  mrSameBetti(betti(explicitResolution),betti(mres(inputIdeal,0)),label+": compact Betti");
  mrCheckComplex(inputIdeal,explicitResolution,label+": compact explicit");
  int stage; int rowIndex; int columnIndex; int variableIndex;
  intmat sourceDegrees; intmat targetDegrees;
  matrix differential;
  vector sourceVector; vector expectedImage; module imageModule;
  intvec entryExponents;
  for (stage=0;stage<size(ranks);stage++)
  {
    sourceDegrees=monresDegrees(compact,stage);
    mrAssert(nrows(sourceDegrees)==nvars(basering),label+": degree rows");
    mrAssert(ncols(sourceDegrees)==ranks[stage+1],label+": degree columns");
    if (stage==0)
    {
      for (variableIndex=1;variableIndex<=nvars(basering);variableIndex++)
      {
        mrAssert(sourceDegrees[variableIndex,1]==0,label+": degree of F0");
      }
    }
    else
    {
      targetDegrees=monresDegrees(compact,stage-1);
      differential=matrix(nativeMaps[stage]);
      mrAssert(nrows(sparseMaps[stage])==ranks[stage] && ncols(sparseMaps[stage])==ranks[stage+1],
               label+": sparse differential dimensions");
      if (stage>1)
      {
        mrAssert(size(ideal(matrix(sparseMaps[stage-1]*sparseMaps[stage])))==0,
                 label+": sparse differential composition");
      }
      mrAssert(nrows(differential)==ranks[stage],label+": matrix rows");
      mrAssert(ncols(differential)==ranks[stage+1],label+": matrix columns");
      sourceVector=0;
      for (columnIndex=1;columnIndex<=ranks[stage+1];columnIndex++)
      {
        sourceVector=sourceVector+(var(1)^2+columnIndex*var(nvars(basering)))*gen(columnIndex);
        for (rowIndex=1;rowIndex<=ranks[stage];rowIndex++)
        {
          if (differential[rowIndex,columnIndex]!=0)
          {
            mrAssert(size(differential[rowIndex,columnIndex])==1,label+": multigraded matrix entry");
            entryExponents=leadexp(differential[rowIndex,columnIndex]);
            for (variableIndex=1;variableIndex<=nvars(basering);variableIndex++)
            {
              mrAssert(entryExponents[variableIndex]==sourceDegrees[variableIndex,columnIndex]-targetDegrees[variableIndex,rowIndex],label+": multigrading");
            }
          }
        }
      }
      imageModule=module(differential*matrix(sourceVector,ranks[stage+1],1));
      expectedImage=imageModule[1];
      mrAssert(monresApply(compact,stage,sourceVector)==expectedImage,label+": direct apply");
    }
  }
  def copied=compact;
  mrAssert(monresRanks(copied)==ranks,label+": object copy");
  return(1);
}

proc mrCheck(ideal inputIdeal, int isSquarefree, string label)
{
  resolution referenceM=mres(inputIdeal,0);
  intmat expected=betti(referenceM);
  resolution candidate=monomialResolution(inputIdeal);
  mrSameBetti(betti(candidate),expected,label+": monomialResolution");
  mrCheckComplex(inputIdeal,candidate,label+": monomialResolution");
  mrCheckBox(inputIdeal,monomialResolutionBox(inputIdeal),label+": monomial box");
  if (isSquarefree)
  {
    candidate=squarefreeResolution(inputIdeal);
    mrSameBetti(betti(candidate),expected,label+": squarefreeResolution");
    mrCheckComplex(inputIdeal,candidate,label+": squarefreeResolution");
    mrCheckBox(inputIdeal,squarefreeResolutionBox(inputIdeal),label+": squarefree box");
  }
  print("MONRES_CHECK_OK "+label);
}

ring rationalRing=0,(x(1..6)),dp;
ideal I=x(1)^2*x(2),x(1)*x(3)^3,x(2)^2*x(4)^2,x(1)^3;
mrCheck(I,0,"rational-nonuniform");
I=x(1)*x(2),x(1)*x(3),x(3)*x(4);
mrCheck(I,1,"nonregular-linear-quotients");
I=x(1)*x(2),x(2)*x(3),x(3)*x(4),x(4)*x(5),x(5)*x(1);
def sparseCycleBox=squarefreeResolutionBox(I);
mrAssert(find(string(sparseCycleBox),"squarefree Lyubeznik")>0,
         "squarefree sparse dispatcher");
int dispatcherCheck=mrCheckBox(I,sparseCycleBox,"squarefree sparse cycle");
def fallbackCycleBox=squarefreeResolutionBox(I,45);
mrAssert(find(string(fallbackCycleBox),"support lattice")>0,
         "squarefree budget fallback dispatcher");
dispatcherCheck=mrCheckBox(I,fallbackCycleBox,"squarefree budget fallback");
I=x(1)*x(2)*x(3),x(4)*x(5)*x(6);
def disjointBox=squarefreeResolutionBox(I);
mrAssert(find(string(disjointBox),"squarefree Lyubeznik")>0,
         "squarefree disjoint-support dispatcher");
dispatcherCheck=mrCheckBox(I,disjointBox,"squarefree disjoint supports");
I=x(1)^2,x(1)*x(2),x(2)^3,x(1)*x(3)^2,x(2)^2*x(3),x(2)*x(3)^3,x(3)^5;
mrCheck(I,0,"stable-mixed-degrees");
I=x(1)*x(2),x(2)^3;
mrCheck(I,0,"formula-degree-two-quotient");
def formulaGeneralBox=monomialResolutionBox(I,4);
mrAssert(monresRanks(formulaGeneralBox)==intvec(1,2,1),"formula general exact budget ranks");
matrix formulaGeneralD1=monresMatrix(formulaGeneralBox,1);
matrix formulaGeneralD2=monresMatrix(formulaGeneralBox,2);
mrAssert(formulaGeneralD1[1,1]==x(1)*x(2) && formulaGeneralD1[1,2]==x(2)^3,
         "formula general augmentation");
mrAssert(formulaGeneralD2[1,1]==-x(2)^2 && formulaGeneralD2[2,1]==x(1),
         "formula general degree-two quotient");
I=x(1)*x(2),x(1)*x(3),x(1)*x(4),x(2)*x(3)*x(4);
mrCheck(I,1,"squarefree-mixed-degrees");
I=0,x(1)*x(2),-x(1)*x(2),x(1)*x(2)*x(3),x(3)*x(4);
mrCheck(I,1,"redundant-squarefree");
I=0;
mrCheck(I,1,"zero");
I=1,x(1),0;
mrCheck(I,1,"unit");
I=x(1)^137*x(2)^5,x(1)^3*x(3)^211,x(2)^109*x(3)^7;
mrCheck(I,0,"large-exponents");
I=x(1)*x(2)*x(5),x(1)*x(2)*x(6),x(1)*x(3)*x(4),x(1)*x(3)*x(6),x(1)*x(4)*x(5),x(2)*x(3)*x(4),x(2)*x(3)*x(5),x(2)*x(4)*x(6),x(3)*x(5)*x(6),x(4)*x(5)*x(6);
mrCheck(I,1,"RP2-rational");
intmat characteristicBetti=betti(squarefreeResolution(I));
mrAssert(ncols(characteristicBetti)==4,"RP2 rational projective dimension");

ring binaryRing=2,(x(1..6)),dp;
ideal I=imap(rationalRing,I);
mrCheck(I,1,"RP2-binary");
intmat characteristicBetti=betti(squarefreeResolution(I));
mrAssert(ncols(characteristicBetti)==5,"RP2 characteristic two torsion");

ring promotionRationalRing=0,(x(1..7)),dp;
// Cancellation creates a coefficient 2 internally on this graph.
ideal I=x(1)*x(2),x(1)*x(5),x(1)*x(7),x(2)*x(4),x(2)*x(6),x(2)*x(7),x(3)*x(4),x(3)*x(5),x(3)*x(6),x(3)*x(7),x(4)*x(5),x(5)*x(7),x(6)*x(7);
def promotionBox=squarefreeResolutionBox(I);
mrAssert(find(string(promotionBox),"squarefree Lyubeznik")>0,
         "squarefree coefficient-promotion dispatcher");
int promotionCheck=mrCheckBox(I,promotionBox,"squarefree coefficient promotion");

ring promotionBinaryRing=2,(x(1..7)),dp;
ideal I=imap(promotionRationalRing,I);
def binaryPromotionBox=squarefreeResolutionBox(I);
mrAssert(find(string(binaryPromotionBox),"squarefree Lyubeznik")>0,
         "squarefree characteristic-two dispatcher");
int binaryPromotionCheck=mrCheckBox(I,binaryPromotionBox,"squarefree characteristic two");

ring smallPrimeRing=3,(x(1..4)),lp;
ideal I=x(1)^3,x(1)*x(2),x(2)*x(3)^2,x(4)^2;
mrCheck(I,0,"prime-lex-order");

ring wideRing=32003,(x(1..70)),dp;
ideal I=x(1)*x(2),x(2)*x(64),x(64)*x(65),x(65)*x(3),x(3)*x(1);
def wideNativeBox=squarefreeResolutionBox(I);
mrAssert(find(string(wideNativeBox),"squarefree Lyubeznik")>0,
         "squarefree two-word support dispatcher");
mrCheck(I,1,"more-than-64-variables");
I=x(70),x(1)*x(2);
mrCheck(I,1,"formula-second-support-word");
monresbox formulaSquarefreeBox=squarefreeResolutionBox(I,4);
mrAssert(monresRanks(formulaSquarefreeBox)==intvec(1,2,1),"formula squarefree exact budget ranks");
matrix formulaSquarefreeD2=monresMatrix(formulaSquarefreeBox,2);
mrAssert(formulaSquarefreeD2[1,1]==-x(1)*x(2) && formulaSquarefreeD2[2,1]==x(70),
         "formula squarefree second support word");
intmat formulaSquarefreeDegree=monresDegrees(formulaSquarefreeBox,2);
mrAssert(formulaSquarefreeDegree[1,1]==1 && formulaSquarefreeDegree[2,1]==1
         && formulaSquarefreeDegree[70,1]==1,
         "formula squarefree multidegree across support words");

// A copy keeps its maps alive. Editing an extracted smatrix affects only that matrix.
sparseresolution originalSparse=sparseResolution(formulaSquarefreeBox);
sparseresolution copiedSparse;
copiedSparse=originalSparse;
kill originalSparse;
smatrix extracted=copiedSparse[2];
poly expectedEntry=extracted[1,1];
extracted[1,1]=0;
smatrix extractedAgain=copiedSparse[2];
smatrix temporaryMap=sparseResolution(formulaSquarefreeBox)[2];
mrAssert(temporaryMap==extractedAgain,"index temporary sparse resolution");
mrAssert(expectedEntry==-x(1)*x(2) && extracted[1,1]==0 && extractedAgain[1,1]==expectedEntry,
         "sparse resolution owns independent maps");

newstruct("mrWrappedBox","monresbox value");
proc mrSparse(mrWrappedBox b) { return(sparseResolution(b.value)); }
proc mrDense(mrWrappedBox b) { return(denseResolution(b.value)); }
system("install","mrWrappedBox","sparseresolution",mrSparse,1);
system("install","mrWrappedBox","resolution",mrDense,1);
mrWrappedBox wrapped;
wrapped.value=formulaSquarefreeBox;
mrAssert(sparseResolution(wrapped)[2]==extractedAgain,"sparse conversion dispatch");
mrSameBetti(betti(denseResolution(wrapped)),betti(copiedSparse),"dense conversion dispatch");

// The known rejection output is part of the standard regression reference.
"reject invalid conversion arguments";
sparseResolution(1);
sparseResolution(formulaSquarefreeBox,1);
denseResolution(1);
denseResolution(copiedSparse,1);
"reject invalid sparse differential indices";
copiedSparse[0];
copiedSparse[size(copiedSparse)+1];
"reject invalid direct differential requests";
monresSparseMatrix(formulaSquarefreeBox,0);
monresMatrix(formulaSquarefreeBox,size(copiedSparse)+1);
monresSparseMatrix(formulaSquarefreeBox,"1");
"reject sparse differential extraction in a different basering";
setring smallPrimeRing;
copiedSparse[1];
sparseResolution(formulaSquarefreeBox);
denseResolution(copiedSparse);
setring wideRing;
"reject a nonmonomial generator";
monomialResolution(ideal(x(1)+x(2)));
"reject a nonsquarefree generator";
squarefreeResolution(ideal(x(1)^2));
"reject an invalid construction budget";
monomialResolution(I,0);

ring manyGeneratorRing=32003,(x(1..13)),dp;
ideal I;
int firstVariable; int secondVariable; int generatorIndex=1;
for (firstVariable=1;firstVariable<=13;firstVariable++)
{
  for (secondVariable=firstVariable+1;secondVariable<=13;secondVariable++)
  {
    if (secondVariable!=firstVariable+1
        && !(firstVariable==1 && secondVariable==13))
    {
      I[generatorIndex]=var(firstVariable)*var(secondVariable);
      generatorIndex++;
    }
  }
}
mrAssert(size(I)==65,"two-word generator-face input size");
"exercise a two-word generator-face mask under a tight budget";
squarefreeResolutionBox(I,66);

// A two-variable staircase has one minimal syzygy per consecutive pair.
// Lower total degrees at dyadic midpoints keep its Lyubeznik complex small.
ring staircaseRing=32003,(x,y),dp;
ideal staircase;
int i; int q; int level;
for (i=1;i<=65;i++)
{
  q=i; level=0;
  while (q%2==0) { q=q div 2; level++; }
  staircase[i]=x^(8*i)*y^(660-8*i-level);
}
staircase[66]=-staircase[1];
staircase[67]=staircase[33]*y;
staircase[68]=staircase[65];
def staircaseBox=monomialResolutionBox(staircase);
mrAssert(monresRanks(staircaseBox)==intvec(1,65,64),"general two-word staircase ranks");
matrix d1=monresMatrix(staircaseBox,1);
matrix d2=monresMatrix(staircaseBox,2);
mrAssert(size(ideal(d1*d2))==0,"general two-word staircase composition");
int lastRowUsed=0;
for (i=1;i<=64;i++) { if (d2[65,i]!=0) { lastRowUsed=1; } }
mrAssert(lastRowUsed,"staircase syzygy uses generator 65");

// On this relabeled cycle the degree/lex order has one local minimum.
// The internal cycle ordering must restore the original F1 coordinates.
proc mrCheckCycleOrder(ideal J, intvec expectedOrder, def compact, string label)
{
  matrix firstMap=monresMatrix(compact,1);
  for (int j=1;j<=size(expectedOrder);j++)
  {
    mrAssert(firstMap[1,j]==J[expectedOrder[j]],label+": first map order");
  }
  matrix secondMap=monresMatrix(compact,2);
  mrAssert(size(ideal(firstMap*secondMap))==0,label+": second map row permutation");
  mrCheckComplex(J,denseResolution(compact),label);
  return(1);
}
ring cycleOrderRing=32003,(v(1..8)),dp;
intvec vertices=1,3,4,6,8,7,5,2;
intvec weights=2,4,6,8,10,12,14,17;
ideal edges,weightedEdges;
int edge; int successor;
for (edge=1;edge<=8;edge++)
{
  successor=(edge%8)+1;
  edges[edge]=var(vertices[edge])*var(vertices[successor]);
  weightedEdges[edge]=var(vertices[edge])^weights[edge]*var(vertices[successor])^weights[successor];
}
int cycleOrderCheck=mrCheckCycleOrder(edges,intvec(8,1,7,2,3,6,4,5),
                         squarefreeResolutionBox(edges),"relabeled squarefree cycle");
cycleOrderCheck=mrCheckCycleOrder(weightedEdges,intvec(1,2,3,4,8,5,6,7),
                    monomialResolutionBox(weightedEdges),"relabeled weighted cycle");

tst_status(1);$

LIB "tst.lib"; tst_init();

ring r=0,(x,y,z),dp;
module m=gen(1),gen(3),[x,y,0,z],[x+y,0,0,0,1];
smatrix M;
print(m);
print(prune_map(m,M)); // pruned module
print(m*M); // apply map
print(M); // map
//  0-module
m=[0];
print(m);
print(prune_map(m,M)); // pruned module
print(m*M); // apply map
print(M); // map
// ------------
ring R;
module m=[1],[x],[0,z],[0,0,1];
smatrix t;
matrix mm;
prune_map (m,t);
prune_map (m,1);
prune_map (m,mm);

// Old-style subquotient representation: G gives generators and R gives the
// relations in the common ambient free module. The output matrix C records
// the surviving generators, so G*C realizes the pruned presentation.
ring q=0,(x,y,z),dp;
matrix G[3][3]=1,0,0,
                 0,1,0,
                 0,0,1;
matrix H[3][2]=1,0,
                 x,y,
                 0,z;
matrix C;
matrix P=prune_map(G,H,C);
nrows(P),ncols(P);
print(P);
nrows(C),ncols(C);
print(C);
print(G*C);

matrix zeroRelations[3][1];
matrix freeMap;
matrix freePresentation=prune_map(G,zeroRelations,freeMap);
nrows(freePresentation),ncols(freePresentation);
print(freeMap);

matrix zeroMap;
matrix zeroPresentation=prune_map(G,G,zeroMap);
nrows(zeroPresentation),ncols(zeroPresentation);
nrows(zeroMap),ncols(zeroMap);

// Unit pivots need not remove adjacent generators in their original order.
matrix G4[4][4]=1,0,0,0,
                  0,1,0,0,
                  0,0,1,0,
                  0,0,0,1;
matrix H4[4][2]=1,0,
                  0,0,
                  0,1,
                  0,0;
matrix C4;
matrix P4=prune_map(G4,H4,C4);
nrows(P4),ncols(P4);
print(C4);
print(G4*C4);

attrib(G,"isHomog",intvec(1,0,0));
attrib(H,"isHomog",intvec(1,0,0));
matrix gradedMap;
matrix gradedPresentation=prune_map(G,H,gradedMap);
attrib(gradedPresentation,"isHomog");


tst_status(1);$

#ifndef TEST_TLS_VERIFIER_OWNER_H
#define TEST_TLS_VERIFIER_OWNER_H

/* A verifier is a real child of its client Session. Give its callback context
 * an actual independently counted leaf; never certify a legacy opaque verifier. */
typedef struct TrustOwner {volatile int32 refs;const void* claim;bool cleared;} TrustOwner;
static bool trustCount(const void* data,size_t* count)
{const TrustOwner* t=data;if(!t||!count||t->cleared)return false;int32 n=__xrtAtomicRefLoad(&t->refs);if(n<=0)return false;*count=(size_t)n;return true;}
static bool trustTrace(const void* data,xrtownershipvisitor visit,ptr user)
{(void)user;size_t n;return visit&&trustCount(data,&n);}
static const xrtownershipops trustOps={trustCount,trustTrace};
static bool trustHold(const void* data)
{TrustOwner* t=(TrustOwner*)data;xrtownershipscope m={0};if(!xrtOwnershipMutationBegin(&m))return false;bool ok=!t->cleared&&xrtRefRetain(&t->refs)>=0;CHECK(xrtOwnershipScopeEnd(&m));return ok;}
static void trustDrop(ptr data)
{TrustOwner* t=data;int32 n=xrtOwnershipRefRelease(&t->refs);CHECK(n>=0);if(!n)xrtFree(t);}
static void trustAdapterDrop(const void* data){trustDrop((ptr)data);}
static bool trustClaim(const void* data,const void* token)
{TrustOwner* t=(TrustOwner*)data;size_t n;if(!token||(t->claim&&t->claim!=token)||!trustCount(t,&n))return false;t->claim=token;return true;}
static void trustRestore(const void* data,const void* token)
{TrustOwner* t=(TrustOwner*)data;CHECK(t->claim==token&&!t->cleared);t->claim=NULL;}
static void trustClear(const void* data,const void* token)
{TrustOwner* t=(TrustOwner*)data;CHECK(t->claim==token&&!t->cleared);t->cleared=true;}
static bool trustFinish(const void* data,const void* token)
{const TrustOwner* t=data;return t&&t->claim==token&&t->cleared;}
static const xrtownershipadapterv1 trustAdapter={sizeof(trustAdapter),trustHold,trustAdapterDrop,trustClaim,trustRestore,NULL,trustClear,trustFinish};
static xtlsverifydecision trustVerify(const xtlspeer* peer,ptr data)
{(void)data;return testTlsServerAccept(peer,NULL);}
static const xtlsverifiercontextownershipv1 trustPolicy={sizeof(trustPolicy),trustVerify,NULL,NULL,trustDrop,&trustOps};

static xtlsverifier* testTlsOwnedVerifier(void)
{
    TrustOwner* trust=xrtCalloc(1,sizeof(*trust));CHECK(trust);trust->refs=1;
    xtlsverifierconfig v;xrtTlsVerifierConfigInit(&v);v.Verify=trustVerify;v.Release=trustDrop;v.Context=trust;
    xtlsverifylimits limits;xrtTlsVerifyLimitsInit(&limits);xtlsverifier* verifier=xrtTlsVerifierCreateOwnedV1(&v,&limits,&trustPolicy);CHECK(verifier);
    return verifier;
}

static const xrtownershipadapterv1* testTlsTrustAdapter(
    xrtownershipref ref, const xrtownershippreparationv1** prepare)
{
    if(ref.Ops==&trustOps)return &trustAdapter;
    if(ref.Ops==xrtTlsVerifierOwnershipQuiescenceV1Get()->Ops){
        const xtlsverifiercontextownershipv1* policies[]={&trustPolicy};
        return xrtTlsVerifierOwnershipAdapterV1(ref,policies,1,prepare);
    }
    return NULL;
}

#endif

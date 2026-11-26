"""Hold E=1024 and the quadrant schedule fixed; vary only the terminal level."""
from attempt_budget import work


def level8_centre(near, far, sky):
    """Even x=0, central L8 cone, y interior; medium invariant across both rays.

    Each (L,T) spans 512 x cells. Divide by the cone solid angle: child
    weights sum to one for a uniform sky and a transversely uniform stripe.
    """
    ln, tn = near
    lf, tf = far
    l9, t9 = ln + tn*lf, tn*tf
    top9_terminal = t9*sky
    merged9 = l9 + t9*sky  # next L9 column is exterior
    return (top9_terminal + merged9)/2, tn*sky


if __name__ == "__main__":
    for level in range(10):
        sites = (512 >> level)*1024
        n = 2 << level
        print(f"L{level}: warm I/R {sites*(n+1):,}/{sites*n:,}, cold {4*sites*(n+1):,}/{4*sites*n:,}")

    for q in (1,4):
        before, after = work(1024,q), work(1024,q,8)
        for stage in before:
            print(q,stage,before[stage],after[stage],after[stage]-before[stage])
        saved = sum(before.values())-sum(after.values())
        assert saved == q*(1049600+1048576)
        print(q,"total",sum(before.values()),sum(after.values()),-saved)

    clear = (0,1)
    for label,far,sky in [("vacuum",clear,1),("black wall",(0,0),1),
                          ("emitting stripe",(1,0),0),("attenuator",(0,.5),1)]:
        print(label,"normalized R8 under top9/top8",level8_centre(clear,far,sky))

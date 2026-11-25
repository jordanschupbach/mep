#import "Shapes.h"
#include <stdio.h>

int main(void) {
    @autoreleasepool {
        Shape *sq = [Shape unitSquare];
        NSArray<Shape *> *all = @[sq, [[Shape alloc] initWithName:@"tri" sides:3]];
        for (Shape *s in all) {
            printf("%s %f\n", s.name.UTF8String, [s area]);
        }
        id any = [[Shape alloc] initWithName:@"c" sides:0];
        [sq scaleBy:2.0 around:0 y:0];
        double p = ShapePerimeter(sq, 1.0);
        printf("%f %ld\n", p, (long)[any sides]);
    }
    return 0;
}
